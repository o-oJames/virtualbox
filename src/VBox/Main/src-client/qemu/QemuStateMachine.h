/* $Id$ */
/** @file
 * QEMU status/event to VirtualBox machine state mapping for the QEMU
 * x86-on-ARM backend (plan section 7).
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

#ifndef MAIN_INCLUDED_QemuStateMachine_h
#define MAIN_INCLUDED_QemuStateMachine_h
#ifndef RT_WITHOUT_PRAGMA_ONCE
# pragma once
#endif

#include <iprt/json.h>

/** QEMU run states (query-status). */
enum QEMUVMSTATUS
{
    QEMUVMSTATUS_INVALID = 0,
    QEMUVMSTATUS_RUNNING,
    QEMUVMSTATUS_PAUSED,
    QEMUVMSTATUS_SHUTDOWN,
    QEMUVMSTATUS_CRASHED,
    QEMUVMSTATUS_IO_ERROR,
    QEMUVMSTATUS_UNKNOWN
};

/** Actions the backend should take for a QMP event. */
enum QEMUEVENTACTION
{
    QEMUEVENTACTION_NONE = 0,
    /** Guest initiated a clean shutdown (POWERDOWN/SHUTDOWN). */
    QEMUEVENTACTION_SHUTDOWN_EXPECTED,
    /** QEMU stopped execution (STOP). */
    QEMUEVENTACTION_STOPPED,
    /** QEMU resumed execution (RESUME). */
    QEMUEVENTACTION_RESUMED,
    /** Guest reset (RESET). */
    QEMUEVENTACTION_RESET
};

/**
 * QEMU state machine helpers.
 */
class QemuStateMachine
{
public:
    /** Maps a query-status "status" string to a QEMUVMSTATUS value. */
    static QEMUVMSTATUS i_parseStatus(const char *pszStatus);

    /** Maps a QMP event name to a backend action. */
    static QEMUEVENTACTION i_parseEvent(const char *pszEvent);

    /**
     * Extracts the run state from a query-status return value.
     *
     * @returns QEMUVMSTATUS value.
     * @param   hReturn     The query-status "return" JSON value.
     */
    static QEMUVMSTATUS i_queryStatus(RTJSONVAL hReturn);
};

#endif /* !MAIN_INCLUDED_QemuStateMachine_h */
