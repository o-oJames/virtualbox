/* $Id$ */
/** @file
 * QMP (QEMU Machine Protocol) client for the experimental QEMU x86-on-ARM
 * execution backend.
 *
 * Speaks QMP over a private Unix domain socket using IPRT local IPC
 * (RTLOCALIPC_C_FLAGS_NATIVE_NAME) and parses messages with IPRT's JSON
 * parser.  All peer input is treated as untrusted: line sizes are capped and
 * every message is validated before use.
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

#ifndef MAIN_INCLUDED_QemuQmp_h
#define MAIN_INCLUDED_QemuQmp_h
#ifndef RT_WITHOUT_PRAGMA_ONCE
# pragma once
#endif

#include <iprt/critsect.h>
#include <iprt/json.h>
#include <iprt/localipc.h>
#include <iprt/time.h>
#include <list>
#include <VBox/com/string.h>

/** Maximum size of a single QMP message line we are willing to parse. */
#define QEMU_QMP_MAX_LINE_SIZE      (1U * 1024 * 1024)
/** Maximum total bytes buffered for an incomplete line. */
#define QEMU_QMP_MAX_RECV_BUFFER    (2U * 1024 * 1024)

/**
 * QMP client session.
 *
 * Threading: all public methods take an internal critical section, so the
 * monitor thread (event polling) and COM worker threads (command execution)
 * may share one instance.  Commands are serialized; events received while a
 * command is in flight are queued for the monitor thread.
 */
class QemuQmp
{
public:
    QemuQmp();
    ~QemuQmp();

    bool i_isConnected() const { return m_hSession != NIL_RTLOCALIPCSESSION; }

    /**
     * Connects to the QEMU QMP Unix socket, retrying until the timeout.
     *
     * @returns IPRT status code.
     * @param   pszPath         Path of the QMP Unix socket.
     * @param   cTimeoutMs      How long to keep retrying the connect.
     */
    int i_connect(const char *pszPath, RTMSINTERVAL cTimeoutMs);

    /** Disconnects and drops queued events. */
    void i_close();

    /**
     * Reads the QMP greeting and negotiates capabilities.
     *
     * @returns IPRT status code.
     * @param   cTimeoutMs      Response timeout.
     */
    int i_negotiate(RTMSINTERVAL cTimeoutMs);

    /**
     * Executes a QMP command and waits for the matching response.
     *
     * @returns IPRT status code.  VERR_QEMU_QMP_ERROR (via RTErrInfo) is not
     *          used; QMP-level errors are returned as VERR_GENERAL_FAILURE
     *          with the description logged.
     * @param   pszCommand      Command name, e.g. "query-status".
     * @param   pszArgsJson     Optional arguments as a JSON object string.
     * @param   phReturn        Where to store the "return" value on success
     *                          (caller releases with RTJsonValueRelease).
     *                          Optional.
     * @param   cTimeoutMs      Response timeout.
     */
    int i_execute(const char *pszCommand, const char *pszArgsJson,
                  RTJSONVAL *phReturn, RTMSINTERVAL cTimeoutMs);

    /**
     * Polls the socket for incoming messages, queueing events and completing
     * any in-flight command response.
     *
     * @returns IPRT status code.  VERR_TIMEOUT is not an error here.
     * @param   cTimeoutMs      How long to wait for data.
     */
    int i_poll(RTMSINTERVAL cTimeoutMs);

    /**
     * Pops the next queued event.
     *
     * @returns Event JSON value (caller releases), or NIL_RTJSONVAL if none.
     */
    RTJSONVAL i_nextEvent();

private:
    int i_processLine(const char *pszLine, size_t cchLine);
    int i_receiveSome(RTMSINTERVAL cTimeoutMs);

    RTCRITSECT              m_CritSect;
    RTLOCALIPCSESSION       m_hSession;
    com::Utf8Str            m_strRecvBuf;
    uint32_t                m_uNextId;
    std::list<RTJSONVAL>    m_EventQueue;

    bool                    m_fGreetingSeen;

    /* In-flight command response state. */
    bool                    m_fPending;
    uint32_t                m_uPendingId;
    bool                    m_fPendingDone;
    int                     m_rcPending;
    RTJSONVAL               m_hPendingReturn;
};

#endif /* !MAIN_INCLUDED_QemuQmp_h */
