/* ctty.c */
/******************************************************************************/
/* Copyright 2015-2026 Sergei Zhirikov <sfzhi@yahoo.com>                      */
/* This file is a part of "nclogin" (http://github.com/sfzhi/nclogin).        */
/* It is available under GPLv3 (http://www.gnu.org/licenses/gpl-3.0.txt).     */
/*============================================================================*/
#include "main.h"
#include "lock.h"
#include "ctty.h"
#include "util.h"
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
#include <grp.h> // setgrent(), getgrnam(), endgrent()
#include <ctype.h> // isdigit()
#include <stdio.h> // snprintf()
#include <fcntl.h> // open(), O_*, fcntl(), F_?ETFD, FD_CLOEXEC
#include <sys/stat.h> // stat(), S_ISCHR
#include <sys/ioctl.h> // ioctl()
#include <sys/sysmacros.h> // major(), minor()
#include <termios.h> // tcgetsid()
#include <stdlib.h> // strto?l()
#include <unistd.h>
#include <errno.h>
/*----------------------------------------------------------------------------*/
#define DEV_PTS_MIN 136
#define DEV_PTS_MAX 143
/*============================================================================*/
static int cttyfd = -1;
static dev_t cttydev = 0;
static int stdiotoctty = 0;
static char *cttypath = NULL;
static char *cttyname = NULL;
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
#define CTTY_NAME \
  (((cttyname != NULL) && (*cttyname != '\0'))? cttyname: cttypath)
/*============================================================================*/
static dev_t get_ctty_dev(void)
{
  int fd = open("/proc/self/stat", O_RDONLY|O_NOCTTY|O_NOATIME|O_CLOEXEC);
  if (fd >= 0)
  {
    char sbuf[1024];
    ssize_t rsize = read(fd, sbuf, sizeof(sbuf));
    close(fd);
    if (rsize > 0)
    {
      char *cpos = sbuf + rsize;
      if ((size_t)rsize == sizeof(sbuf))
        while ((cpos > sbuf) && (*(--cpos) > ' '));
      *cpos = '\0';
      unsigned int countdown = 7;
      for (cpos = strtok(sbuf, " "); cpos != NULL; cpos = strtok(NULL, " "))
        if (--countdown == 0) break;
      if (cpos != NULL)
      {
        errno = 0;
        char *upto = NULL;
        long long value = strtoll(cpos, &upto, 10);
        if ((upto > cpos) && (*upto <= ' ') && (errno == 0))
          return (dev_t)value;
      }
    }
  }
  return 0;
}
/*----------------------------------------------------------------------------*/
static bool set_ctty_path(const char *path, bool standard)
{
  if ((cttypath = strdup(path)) != NULL)
  {
    if (standard)
      cttyname = cttypath + strlen("/dev/");
    else if (!nclogin_util_canonpath(cttypath))
      strcpy(cttypath, path); // revert partial changes
    else if (memcmp(cttypath, "/dev/", strlen("/dev/")) == 0)
      cttyname = cttypath + strlen("/dev/");
  }
  return cttypath != NULL;
}
/*----------------------------------------------------------------------------*/
static bool try_dev_path(const char *path)
{
  struct stat st;
  return (stat(path, &st) >= 0) &&
    S_ISCHR(st.st_mode) && ((cttydev == 0) || (st.st_rdev == cttydev));
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
static char *try_open_fd(int fd)
{
  if (tcgetsid(fd) == getsid(0))
  {
    char *path;
    struct stat st;
    if ((fstat(fd, &st) >= 0) && S_ISCHR(st.st_mode) &&
        (st.st_rdev == cttydev) && ((path = ttyname(fd)) != NULL) &&
        (strcmp(path, "/dev/tty") != 0) && try_dev_path(path))
    {
      cttyfd = fd;
      return path;
    }
    if (cttyfd < 0)
      cttyfd = fd;
  }
  return NULL;
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
static bool try_cmd_arg(void)
{
  if ((nclogin_config.ctty != NULL) && (*nclogin_config.ctty != '\0') &&
      (strcmp(nclogin_config.ctty, "tty") != 0))
  {
    size_t len = strlen(nclogin_config.ctty) + 1;
    char sbuf[strlen("/dev/") + len];
    memcpy(sbuf + strlen("/dev/"), nclogin_config.ctty, len);
    memcpy(sbuf, "/dev/", strlen("/dev/"));
    return try_dev_path(sbuf) && set_ctty_path(sbuf, false);
  }
  return false;
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
static bool try_pts_path(void)
{
  if ((unsigned int)major(cttydev) == DEV_PTS_MIN)
  {
    char sbuf[strlen("/dev/pts/") + INT_STR_BUF(unsigned int)];
    int len = snprintf(sbuf, sizeof(sbuf),
      "/dev/pts/%u", (unsigned int)minor(cttydev));
    return (len > 0) && ((unsigned int)len < sizeof(sbuf)) &&
      try_dev_path(sbuf) && set_ctty_path(sbuf, true);
  }
  return false;
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
static bool try_stdio_fds(void)
{
  char *path = try_open_fd(STDIN_FILENO);
  if (path == NULL)
    path = try_open_fd(STDOUT_FILENO);
  if (path == NULL)
    path = try_open_fd(STDERR_FILENO);
  return (path != NULL) && set_ctty_path(path, false);
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
static bool try_dev_links(void)
{
  char sbuf[strlen("/sys/dev/char/") + 2 * INT_STR_BUF(unsigned int)];
  int len = snprintf(sbuf, sizeof(sbuf), "/sys/dev/char/%u:%u",
    (unsigned int)major(cttydev), (unsigned int)minor(cttydev));
  if ((len > 0) && ((unsigned int)len < sizeof(sbuf)))
  {
    char lbuf[256];
    char *devpath = NULL;
    bool standard_path = false;
    const size_t offset = strlen("/dev/");
    ssize_t rsize = readlink(sbuf + strlen("/sys"), lbuf + offset,
      sizeof(lbuf) - offset);
    if ((rsize > 0) && ((size_t)rsize < sizeof(lbuf) - offset))
    {
      lbuf[offset + rsize] = '\0';
      if (lbuf[offset] == '/')
        devpath = lbuf + offset;
      else if (memcmp(lbuf + offset, "../",  strlen("../")) == 0)
        devpath = memcpy(lbuf + strlen("../"), "/dev", strlen("/dev"));
      else
        devpath = memcpy(lbuf, "/dev/", strlen("/dev/"));
    }
    else
    {
      rsize = readlink(sbuf, lbuf + offset, sizeof(lbuf) - offset);
      if ((rsize > 0) && ((size_t)rsize < sizeof(lbuf) - offset))
      {
        lbuf[offset + rsize] = '\0';
        char *name = memrchr(lbuf + offset, '/', rsize);
        if (name != NULL)
          memmove(lbuf + offset, name + 1, lbuf + offset + rsize - name);
        devpath = memcpy(lbuf, "/dev/", strlen("/dev/"));
        standard_path = true;
      }
    }
    return (devpath != NULL) &&
      try_dev_path(devpath) && set_ctty_path(devpath, standard_path);
  }
  return false;
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
static bool try_find_ctty(void)
{
  return ((cttydev = get_ctty_dev()) != 0) &&
    (try_cmd_arg() || try_pts_path() || try_stdio_fds() || try_dev_links());
}
/*============================================================================*/
static struct {uid_t uid; gid_t gid; mode_t mode; bool valid;} saved_state;
/*----------------------------------------------------------------------------*/
static bool apply_ctty_perm(mode_t mode, uid_t uid, gid_t gid, const char *act)
{
  bool result = true;
  if (chmod(cttypath, mode) < 0)
  {
    failure("Failed to %s controlling TTY permissions: %m\n", act);
    result = false;
  }
  if (chown(cttypath, uid, gid) < 0)
  {
    failure("Failed to %s controlling TTY ownership: %m\n", act);
    result = false;
  }
  return result;
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
static bool init_ctty_perm(void)
{
  static const mode_t mode = 0600;
  static const uid_t root_uid = 0;
  static const gid_t root_gid = 0;
  if (cttypath != NULL)
  {
    if (nclogin_config.securectty)
    {
      if (nclogin_config.adjustperm)
      {
        saved_state.uid = root_uid;
        saved_state.gid = root_gid;
        saved_state.mode = mode;
        saved_state.valid = true;
      }
      return apply_ctty_perm(mode, root_uid, root_gid, "initialize");
    }
    else if (nclogin_config.adjustperm)
    {
      struct stat st;
      if (stat(cttypath, &st) >= 0)
      {
        saved_state.uid = st.st_uid;
        saved_state.gid = st.st_gid;
        saved_state.mode = st.st_mode;
        saved_state.valid = true;
      }
      else
        failure("Failed to save controlling TTY access rights: %m\n");
    }
  }
  return true;
}
/*----------------------------------------------------------------------------*/
static bool acquire_ctty(int fd)
{
  int flags;
  if (((fd >= 3) || (((flags = fcntl(fd, F_GETFD)) != -1) &&
          (fcntl(fd, F_SETFD, flags&~FD_CLOEXEC) >= 0))) &&
      (!(stdiotoctty & (1 << STDIN_FILENO)) ||
       (fd == STDIN_FILENO) || (dup2(fd, STDIN_FILENO) >= 0)) &&
      (!(stdiotoctty & (1 << STDOUT_FILENO)) ||
       (fd == STDOUT_FILENO) || (dup2(fd, STDOUT_FILENO) >= 0)) &&
      (!(stdiotoctty & (1 << STDERR_FILENO)) ||
       (fd == STDERR_FILENO) || (dup2(fd, STDERR_FILENO) >= 0)) &&
      ((getsid(0) == getpid()) || (setsid() > 0)) &&
      (ioctl(fd, TIOCSCTTY, 1) >= 0))
    return true;
  failure("Failed to acquire controlling TTY: %m\n");
  return false;
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
static bool recycle_ctty(void)
{
  if (cttyfd >= 3)
  {
    close(cttyfd);
    cttyfd = -1;
  }
  if (vhangup() < 0)
  {
    failure("Failed to force TTY device hangup: %m\n");
    return false;
  }
  int fd = open(cttypath, O_RDWR|O_NOCTTY|O_NOATIME|O_CLOEXEC);
  if (fd < 0)
  {
    failure("Failed to reopen controlling TTY: %m\n");
    return false;
  }
  if (!acquire_ctty(fd))
  {
    close(fd);
    return false;
  }
  cttyfd = fd;
  return true;
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
static bool open_new_ctty(void)
{
  errno = 0;
  if ((cttypath != NULL) || try_cmd_arg())
  {
    if (!init_ctty_perm())
      return false;
    int fd = open(cttypath, O_RDWR|O_NOCTTY|O_NOATIME|O_CLOEXEC);
    if (fd >= 0)
    {
      if (nclogin_config.cttyhangup)
      {
        if (((getsid(0) == getpid()) || (setsid() > 0)) &&
          (ioctl(fd, TIOCSCTTY, 1) >= 0) && (vhangup() >= 0))
        {
          close(fd);
          fd = open(cttypath, O_RDWR|O_NOCTTY|O_NOATIME|O_CLOEXEC);
          if (fd < 0)
          {
            failure("Failed to reopen controlling TTY: %m\n");
            return false;
          }
        }
        else
        {
          failure("Failed to force TTY device hangup: %m\n");
          close(fd);
          return false;
        }
      }
      stdiotoctty =
        (1 << STDIN_FILENO) | (1 << STDOUT_FILENO) | (1 << STDERR_FILENO);
      if (acquire_ctty(fd))
      {
        cttyfd = fd;
        infomsg("Changed controlling TTY to '%s'\n", CTTY_NAME);
        return true;
      }
      else
      {
        close(fd);
        return false;
      }
    }
  }
  else if (errno != ENOMEM)
  {
    errno = EINVAL;
  }
  failure("Failed to open controlling TTY: %m\n");
  return false;
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
bool nclogin_ctty_init(void)
{
  if (nclogin_config.changectty)
  {
    const char *path = nclogin_lock_path();
    if ((path == NULL) ||
        !(((*path == '\0') || set_ctty_path(path, true)) && open_new_ctty()))
      return false;
  }
  else
  {
    if (try_find_ctty())
      infomsg("Identified controlling TTY device: %s\n", CTTY_NAME);
    else if (nclogin_config.cttyhangup)
    {
      failure("Failed to identify controlling TTY device\n");
      return false;
    }
    else
      warning("Unable to identify controlling TTY device\n");
    if (!init_ctty_perm())
      return false;
    if (nclogin_config.cttyhangup)
    {
      pid_t sid = getsid(0);
      for (int fd = 0; fd < 3; fd++)
        if (tcgetsid(fd) == sid) stdiotoctty |= 1 << fd;
      if (!recycle_ctty())
        return false;
    }
    else if (cttyfd < 0)
      cttyfd = open("/dev/tty", O_RDONLY|O_NOATIME|O_CLOEXEC);
    if (nclogin_config.ctty == NULL)
      nclogin_config.ctty = cttyname;
  }
  return nclogin_lock_init(cttyfd);
}
/*============================================================================*/
static gid_t get_tty_gid(void)
{
  if (nclogin_config.perm != NULL)
  {
    if (isdigit(*nclogin_config.perm))
    {
      errno = 0;
      char *upto = NULL;
      unsigned long value = strtoul(nclogin_config.perm, &upto, 0);
      if ((upto > nclogin_config.perm) && (*upto == '\0') && (errno == 0))
      {
        if (((unsigned long)(gid_t)value != value) ||
            ((gid_t)value == (gid_t)(-1)) || ((gid_t)value <= 0))
        {
          if (value != 0)
            failure("Invalid controlling TTY group ID: %s\n",
              nclogin_config.perm);
          return 0;
        }
        return (gid_t)value;
      }
    }
    gid_t gid = 0;
    struct group *gr;
    setgrent();
    do {
      errno = 0;
      gr = getgrnam(nclogin_config.perm);
    } while ((gr == NULL) && (errno == EINTR));
    if (gr != NULL)
      gid = gr->gr_gid;
    else if (errno != 0)
      failure("Failed to look up controlling TTY group by name: %m\n");
    else
      failure("Could not find controlling TTY group named '%s'\n",
        nclogin_config.perm);
    endgrent();
    return gid;
  }
  return 0;
}
/*- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
void nclogin_ctty_user(uid_t uid, gid_t gid)
{
  if ((cttypath != NULL) && nclogin_config.adjustperm &&
      (saved_state.valid || !nclogin_config.subprocess))
  {
    mode_t mode = 0600;
    gid_t tty_gid = get_tty_gid();
    if (tty_gid > 0) {
      gid = tty_gid;
      mode |= 0020;
    }
    apply_ctty_perm(mode, uid, gid, "adjust");
  }
}
/*----------------------------------------------------------------------------*/
bool nclogin_ctty_swap(bool user)
{
  if (!user)
  {
    if (saved_state.valid &&
        !apply_ctty_perm(saved_state.mode, saved_state.uid, saved_state.gid,
          "restore") && nclogin_config.securectty)
      return false;
    if (nclogin_config.cttyhangup)
      return recycle_ctty();
  }
  else if ((nclogin_config.newsession? setsid(): setpgid(0, 0)) < 0)
  {
    failure("Failed to create new %s: %m\n",
        nclogin_config.newsession? "session": "process group");
    return false;
  }
  if ((cttyfd >= 0)? ((nclogin_config.newsession?
          ioctl(cttyfd, TIOCSCTTY, 1): tcsetpgrp(cttyfd, getpid())) < 0):
      (errno = ENOENT))
  {
    failure("Failed to %s: %m\n", nclogin_config.newsession?
        "transfer controlling tty": "switch active process group");
    return false;
  }
  return true;
}
/*============================================================================*/
