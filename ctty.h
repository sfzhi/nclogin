/* ctty.h */
/******************************************************************************/
/* Copyright 2015-2026 Sergei Zhirikov <sfzhi@yahoo.com>                      */
/* This file is a part of "nclogin" (http://github.com/sfzhi/nclogin).        */
/* It is available under GPLv3 (http://www.gnu.org/licenses/gpl-3.0.txt).     */
/*============================================================================*/
extern bool nclogin_ctty_init(void);
extern void nclogin_ctty_user(uid_t uid, gid_t gid);
extern bool nclogin_ctty_swap(bool user);
/*============================================================================*/
