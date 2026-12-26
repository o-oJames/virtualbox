/* $Id$ */
/** @file
 * QEMU child process management implementation.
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
#include "QemuProcess.h"

#include <iprt/env.h>
#include <iprt/err.h>
#include <iprt/handle.h>
#include <iprt/log.h>
#include <iprt/string.h>
#include <iprt/thread.h>
#include <iprt/time.h>
#include <VBox/log.h>

QemuProcess::QemuProcess()
    : m_hProcess(NIL_RTPROCESS)
    , m_hStderrRead(NIL_RTPIPE)
    , m_hStderrLog(NIL_RTFILE)
{
}

QemuProcess::~QemuProcess()
{
    i_terminate();
    i_closeStderr();
}

int QemuProcess::i_launch(const char *pszBinary, const std::vector<com::Utf8Str> &aArgs,
                          const char *pszStderrLog)
{
    AssertReturn(pszBinary && *pszBinary, VERR_INVALID_PARAMETER);
    AssertReturn(m_hProcess == NIL_RTPROCESS, VERR_ALREADY_EXISTS);

    /* Build a NULL-terminated argv array; argv[0] is the binary itself. */
    std::vector<const char *> apszArgs;
    apszArgs.push_back(pszBinary);
    for (size_t i = 0; i < aArgs.size(); i++)
        apszArgs.push_back(aArgs[i].c_str());
    apszArgs.push_back(NULL);

    if (pszStderrLog && *pszStderrLog)
    {
        int rc = RTFileOpen(&m_hStderrLog, pszStderrLog,
                            RTFILE_O_OPEN_CREATE | RTFILE_O_WRITE | RTFILE_O_APPEND | RTFILE_O_DENY_NONE);
        if (RT_FAILURE(rc))
        {
            LogRel(("QEMU: Failed to open stderr log '%s': %Rrc\n", pszStderrLog, rc));
            m_hStderrLog = NIL_RTFILE;
        }
    }

    /* Capture stderr through a pipe so it can be folded into the VM log. */
    RTHANDLE hStdErr;
    hStdErr.enmType = RTHANDLETYPE_PIPE;
    hStdErr.u.hPipe = NIL_RTPIPE;
    int rc = RTPipeCreate(&m_hStderrRead, &hStdErr.u.hPipe, RTPIPE_C_INHERIT_WRITE);
    if (RT_FAILURE(rc))
    {
        LogRel(("QEMU: Failed to create stderr pipe: %Rrc\n", rc));
        m_hStderrRead = NIL_RTPIPE;
        hStdErr.enmType = RTHANDLETYPE_INVALID;
    }

    uint32_t fFlags = RTPROC_FLAGS_SEARCH_PATH;
    rc = RTProcCreateEx(pszBinary, &apszArgs[0], RTENV_DEFAULT, fFlags,
                        NULL /*phStdIn*/, NULL /*phStdOut*/,
                        hStdErr.enmType != RTHANDLETYPE_INVALID ? &hStdErr : NULL /*phStdErr*/,
                        NULL /*pszAsUser*/, NULL /*pszPassword*/, NULL /*pvExtraData*/,
                        &m_hProcess);
    if (hStdErr.u.hPipe != NIL_RTPIPE)
    {
        RTPipeClose(hStdErr.u.hPipe); /* parent's copy of the write end */
        hStdErr.u.hPipe = NIL_RTPIPE;
    }
    if (RT_FAILURE(rc))
    {
        LogRel(("QEMU: Failed to launch '%s': %Rrc\n", pszBinary, rc));
        m_hProcess = NIL_RTPROCESS;
        i_closeStderr();
        return rc;
    }

    LogRel(("QEMU: Launched '%s' with pid %u\n", pszBinary, (uint32_t)m_hProcess));
    return VINF_SUCCESS;
}

int QemuProcess::i_wait(RTMSINTERVAL cTimeoutMs, PRTPROCSTATUS pStatus)
{
    if (m_hProcess == NIL_RTPROCESS)
        return VERR_PROCESS_NOT_FOUND;

    uint64_t const tsDeadline = cTimeoutMs == RT_INDEFINITE_WAIT
                              ? UINT64_MAX : RTTimeMilliTS() + cTimeoutMs;
    for (;;)
    {
        RTPROCSTATUS Status;
        int rc = RTProcWait(m_hProcess, RTPROCWAIT_FLAGS_NOBLOCK, &Status);
        if (RT_SUCCESS(rc))
        {
            m_hProcess = NIL_RTPROCESS;
            if (pStatus)
                *pStatus = Status;
            return VINF_SUCCESS;
        }
        if (rc != VERR_PROCESS_RUNNING)
        {
            m_hProcess = NIL_RTPROCESS;
            return rc;
        }
        if (RTTimeMilliTS() >= tsDeadline)
            return VERR_TIMEOUT;
        RTThreadSleep(50);
    }
}

int QemuProcess::i_terminate()
{
    if (m_hProcess == NIL_RTPROCESS)
        return VINF_SUCCESS;

    RTPROCSTATUS Status;
    int rc = i_wait(2000, &Status);
    if (rc == VERR_TIMEOUT)
    {
        LogRel(("QEMU: Process %u did not exit in time, terminating\n", (uint32_t)m_hProcess));
        RTProcTerminate(m_hProcess);
        rc = i_wait(5000, &Status);
        if (rc == VERR_TIMEOUT)
        {
            LogRel(("QEMU: Process %u still alive after terminate\n", (uint32_t)m_hProcess));
            return VERR_TIMEOUT;
        }
    }
    return RT_SUCCESS(rc) ? VINF_SUCCESS : rc;
}

int QemuProcess::i_pumpStderr()
{
    if (m_hStderrRead == NIL_RTPIPE)
        return VINF_SUCCESS;

    /* Only read when data is available; the monitor must not block here. */
    int rc = RTPipeSelectOne(m_hStderrRead, 0);
    if (rc == VERR_TIMEOUT)
        return VINF_SUCCESS;
    if (RT_FAILURE(rc))
        return rc;

    char achBuf[4096];
    size_t cbRead = 0;
    rc = RTPipeReadBlocking(m_hStderrRead, achBuf, sizeof(achBuf) - 1, &cbRead);
    if (RT_FAILURE(rc))
        return rc;
    if (cbRead == 0)
        return VINF_SUCCESS;
    achBuf[cbRead] = '\0';

    LogRel(("QEMU: %s", achBuf));
    if (m_hStderrLog != NIL_RTFILE)
    {
        size_t cbWritten = 0;
        RTFileWrite(m_hStderrLog, achBuf, cbRead, &cbWritten);
    }
    return VINF_SUCCESS;
}

void QemuProcess::i_closeStderr()
{
    if (m_hStderrRead != NIL_RTPIPE)
    {
        RTPipeClose(m_hStderrRead);
        m_hStderrRead = NIL_RTPIPE;
    }
    if (m_hStderrLog != NIL_RTFILE)
    {
        RTFileClose(m_hStderrLog);
        m_hStderrLog = NIL_RTFILE;
    }
}
