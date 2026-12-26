/* $Id$ */
/** @file
 * QEMU state machine implementation.
 */

/*
 * Copyright (C) 2026 Oracle and/or its affiliates.
 *
 * This file is part of VirtualBox base platform packages, as
 * available from https://www.virtualbox.org.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation, in version 3 of the
 * License.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <https://www.gnu.org/licenses>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

#define LOG_GROUP LOG_GROUP_MAIN_CONSOLE
#include "QemuStateMachine.h"

#include <iprt/err.h>
#include <iprt/string.h>
#include <VBox/log.h>

/*static*/ QEMUVMSTATUS QemuStateMachine::i_parseStatus(const char *pszStatus)
{
    if (!pszStatus)
        return QEMUVMSTATUS_INVALID;
    if (!RTStrCmp(pszStatus, "running"))
        return QEMUVMSTATUS_RUNNING;
    if (!RTStrCmp(pszStatus, "paused"))
        return QEMUVMSTATUS_PAUSED;
    if (!RTStrCmp(pszStatus, "shutdown"))
        return QEMUVMSTATUS_SHUTDOWN;
    if (!RTStrCmp(pszStatus, "crashed"))
        return QEMUVMSTATUS_CRASHED;
    if (!RTStrCmp(pszStatus, "io-error"))
        return QEMUVMSTATUS_IO_ERROR;
    return QEMUVMSTATUS_UNKNOWN;
}

/*static*/ QEMUEVENTACTION QemuStateMachine::i_parseEvent(const char *pszEvent)
{
    if (!pszEvent)
        return QEMUEVENTACTION_NONE;
    if (   !RTStrCmp(pszEvent, "SHUTDOWN")
        || !RTStrCmp(pszEvent, "POWERDOWN"))
        return QEMUEVENTACTION_SHUTDOWN_EXPECTED;
    if (!RTStrCmp(pszEvent, "STOP"))
        return QEMUEVENTACTION_STOPPED;
    if (!RTStrCmp(pszEvent, "RESUME"))
        return QEMUEVENTACTION_RESUMED;
    if (!RTStrCmp(pszEvent, "RESET"))
        return QEMUEVENTACTION_RESET;
    return QEMUEVENTACTION_NONE;
}

/*static*/ QEMUVMSTATUS QemuStateMachine::i_queryStatus(RTJSONVAL hReturn)
{
    if (hReturn == NIL_RTJSONVAL)
        return QEMUVMSTATUS_INVALID;
    RTJSONVAL hStatus = NIL_RTJSONVAL;
    QEMUVMSTATUS enmStatus = QEMUVMSTATUS_INVALID;
    if (RT_SUCCESS(RTJsonValueQueryByName(hReturn, "status", &hStatus)))
    {
        if (RTJsonValueGetType(hStatus) == RTJSONVALTYPE_STRING)
            enmStatus = i_parseStatus(RTJsonValueGetString(hStatus));
        RTJsonValueRelease(hStatus);
    }
    return enmStatus;
}
