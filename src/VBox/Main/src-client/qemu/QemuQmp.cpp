/* $Id$ */
/** @file
 * QMP client implementation for the QEMU x86-on-ARM backend.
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
#include "QemuQmp.h"

#include <iprt/err.h>
#include <iprt/log.h>
#include <iprt/string.h>
#include <iprt/thread.h>
#include <VBox/log.h>

QemuQmp::QemuQmp()
    : m_hSession(NIL_RTLOCALIPCSESSION)
    , m_uNextId(0)
    , m_fGreetingSeen(false)
    , m_fPending(false)
    , m_uPendingId(0)
    , m_fPendingDone(false)
    , m_rcPending(VINF_SUCCESS)
    , m_hPendingReturn(NIL_RTJSONVAL)
{
    RTCritSectInit(&m_CritSect);
}

QemuQmp::~QemuQmp()
{
    i_close();
    RTCritSectDelete(&m_CritSect);
}

int QemuQmp::i_connect(const char *pszPath, RTMSINTERVAL cTimeoutMs)
{
    AssertReturn(pszPath && *pszPath, VERR_INVALID_PARAMETER);

    RTCritSectEnter(&m_CritSect);
    if (m_hSession != NIL_RTLOCALIPCSESSION)
    {
        RTCritSectLeave(&m_CritSect);
        return VERR_ALREADY_EXISTS;
    }

    uint64_t const tsDeadline = RTTimeMilliTS() + cTimeoutMs;
    int rc;
    for (;;)
    {
        rc = RTLocalIpcSessionConnect(&m_hSession, pszPath, RTLOCALIPC_C_FLAGS_NATIVE_NAME);
        if (RT_SUCCESS(rc))
            break;
        if (   rc != VERR_FILE_NOT_FOUND
            && rc != VERR_PATH_NOT_FOUND
            && rc != VERR_NET_CONNECTION_REFUSED)
            break;
        if (RTTimeMilliTS() >= tsDeadline)
        {
            rc = VERR_TIMEOUT;
            break;
        }
        RTThreadSleep(100);
    }

    if (RT_SUCCESS(rc))
    {
        /* Best-effort same-user verification; not implemented on all hosts. */
        int rc2 = RTLocalIpcSessionVerifySameUser(m_hSession);
        if (RT_FAILURE(rc2) && rc2 != VERR_NOT_SUPPORTED)
        {
            LogRel(("QEMU/QMP: Same-user verification failed: %Rrc\n", rc2));
            RTLocalIpcSessionClose(m_hSession);
            m_hSession = NIL_RTLOCALIPCSESSION;
            rc = rc2;
        }
    }
    if (RT_FAILURE(rc))
        LogRel(("QEMU/QMP: Failed to connect to '%s': %Rrc\n", pszPath, rc));
    RTCritSectLeave(&m_CritSect);
    return rc;
}

void QemuQmp::i_close()
{
    RTCritSectEnter(&m_CritSect);
    if (m_hSession != NIL_RTLOCALIPCSESSION)
    {
        RTLocalIpcSessionClose(m_hSession);
        m_hSession = NIL_RTLOCALIPCSESSION;
    }
    m_strRecvBuf.setNull();
    for (std::list<RTJSONVAL>::iterator it = m_EventQueue.begin(); it != m_EventQueue.end(); ++it)
        RTJsonValueRelease(*it);
    m_EventQueue.clear();
    if (m_hPendingReturn != NIL_RTJSONVAL)
    {
        RTJsonValueRelease(m_hPendingReturn);
        m_hPendingReturn = NIL_RTJSONVAL;
    }
    m_fPending = false;
    m_fPendingDone = false;
    m_fGreetingSeen = false;
    RTCritSectLeave(&m_CritSect);
}

int QemuQmp::i_receiveSome(RTMSINTERVAL cTimeoutMs)
{
    char achBuf[4096];
    size_t cbRead = 0;
    uint64_t const tsDeadline = RTTimeMilliTS() + cTimeoutMs;
    for (;;)
    {
        int rc = RTLocalIpcSessionReadNB(m_hSession, achBuf, sizeof(achBuf), &cbRead);
        if (RT_SUCCESS(rc) && cbRead > 0)
        {
            if (m_strRecvBuf.length() + cbRead > QEMU_QMP_MAX_RECV_BUFFER)
            {
                LogRel(("QEMU/QMP: Receive buffer limit exceeded, dropping connection\n"));
                return VERR_BUFFER_OVERFLOW;
            }
            m_strRecvBuf.append(achBuf, cbRead);
            return VINF_SUCCESS;
        }
        if (RT_FAILURE(rc) && rc != VERR_TRY_AGAIN && rc != VERR_TIMEOUT)
            return rc;
        if (RTTimeMilliTS() >= tsDeadline)
            return VERR_TIMEOUT;
        RTThreadSleep(20);
    }
}

int QemuQmp::i_processLine(const char *pszLine, size_t cchLine)
{
    if (cchLine == 0)
        return VINF_SUCCESS;
    if (cchLine > QEMU_QMP_MAX_LINE_SIZE)
    {
        LogRel(("QEMU/QMP: Oversized message (%zu bytes), dropping connection\n", cchLine));
        return VERR_BUFFER_OVERFLOW;
    }

    LogFlow(("QEMU/QMP: <<< %.*s\n", (int)cchLine, pszLine));
    RTJSONVAL hMsg = NIL_RTJSONVAL;
    int rc = RTJsonParseFromString(&hMsg, 0 /*fFlags*/, pszLine, NULL /*pErrInfo*/);
    if (RT_FAILURE(rc))
    {
        LogRel(("QEMU/QMP: Malformed JSON message (%Rrc), dropping connection\n", rc));
        return rc;
    }

    /* Greeting? */
    RTJSONVAL hQmp = NIL_RTJSONVAL;
    if (RT_SUCCESS(RTJsonValueQueryByName(hMsg, "QMP", &hQmp)))
    {
        m_fGreetingSeen = true;
        RTJsonValueRelease(hQmp);
    }

    /* Event? */
    RTJSONVAL hEvent = NIL_RTJSONVAL;
    if (RT_SUCCESS(RTJsonValueQueryByName(hMsg, "event", &hEvent)))
    {
        if (RTJsonValueGetType(hEvent) == RTJSONVALTYPE_STRING)
        {
            LogFlow(("QEMU/QMP: Event '%s'\n", RTJsonValueGetString(hEvent)));
            m_EventQueue.push_back(hMsg);
            hMsg = NIL_RTJSONVAL; /* ownership transferred to the queue */
        }
        RTJsonValueRelease(hEvent);
    }
    /* Response to our in-flight command? */
    else if (m_fPending)
    {
        RTJSONVAL hId = NIL_RTJSONVAL;
        if (RT_SUCCESS(RTJsonValueQueryByName(hMsg, "id", &hId)))
        {
            if (RTJsonValueGetType(hId) == RTJSONVALTYPE_STRING)
            {
                char szId[32];
                RTStrPrintf(szId, sizeof(szId), "vbox-%u", m_uPendingId);
                if (!RTStrCmp(RTJsonValueGetString(hId), szId))
                {
                    RTJSONVAL hError = NIL_RTJSONVAL;
                    if (RT_SUCCESS(RTJsonValueQueryByName(hMsg, "error", &hError)))
                    {
                        RTJSONVAL hDesc = NIL_RTJSONVAL;
                        const char *pszDesc = "unknown error";
                        if (RT_SUCCESS(RTJsonValueQueryByName(hError, "desc", &hDesc)))
                        {
                            if (RTJsonValueGetType(hDesc) == RTJSONVALTYPE_STRING)
                                pszDesc = RTJsonValueGetString(hDesc);
                            RTJsonValueRelease(hDesc);
                        }
                        LogRel(("QEMU/QMP: Command error: %s\n", pszDesc));
                        RTJsonValueRelease(hError);
                        m_rcPending = VERR_GENERAL_FAILURE;
                    }
                    else
                    {
                        RTJSONVAL hReturn = NIL_RTJSONVAL;
                        if (RT_SUCCESS(RTJsonValueQueryByName(hMsg, "return", &hReturn)))
                        {
                            m_hPendingReturn = hReturn; /* ownership transferred */
                            hReturn = NIL_RTJSONVAL;
                        }
                        m_rcPending = VINF_SUCCESS;
                    }
                    m_fPendingDone = true;
                }
            }
            RTJsonValueRelease(hId);
        }
    }
    /* Greeting or unsolicited message: ignore. */

    if (hMsg != NIL_RTJSONVAL)
        RTJsonValueRelease(hMsg);
    return VINF_SUCCESS;
}

int QemuQmp::i_poll(RTMSINTERVAL cTimeoutMs)
{
    RTCritSectEnter(&m_CritSect);
    int rc;
    if (m_hSession == NIL_RTLOCALIPCSESSION)
        rc = VERR_INVALID_STATE;
    else
    {
        rc = i_receiveSome(cTimeoutMs);
        if (RT_SUCCESS(rc))
        {
            /* Process all complete lines. */
            size_t off = 0;
            for (;;)
            {
                size_t const cch = m_strRecvBuf.length();
                const char *pszNl = (const char *)memchr(m_strRecvBuf.c_str() + off, '\n', cch - off);
                if (!pszNl)
                    break;
                size_t const cchLine = pszNl - (m_strRecvBuf.c_str() + off);
                rc = i_processLine(m_strRecvBuf.c_str() + off, cchLine);
                off += cchLine + 1;
                if (RT_FAILURE(rc))
                    break;
            }
            if (RT_SUCCESS(rc) && off > 0)
                m_strRecvBuf = com::Utf8Str(m_strRecvBuf.c_str() + off, m_strRecvBuf.length() - off);
        }
        else if (rc == VERR_TIMEOUT)
            rc = VINF_SUCCESS; /* nothing to read is not an error */
    }
    RTCritSectLeave(&m_CritSect);
    return rc;
}

RTJSONVAL QemuQmp::i_nextEvent()
{
    RTCritSectEnter(&m_CritSect);
    RTJSONVAL hEvent = NIL_RTJSONVAL;
    if (!m_EventQueue.empty())
    {
        hEvent = m_EventQueue.front();
        m_EventQueue.pop_front();
    }
    RTCritSectLeave(&m_CritSect);
    return hEvent;
}

int QemuQmp::i_negotiate(RTMSINTERVAL cTimeoutMs)
{
    /* Wait for the greeting (i_poll consumes and flags it). */
    uint64_t const tsDeadline = RTTimeMilliTS() + cTimeoutMs;
    for (;;)
    {
        RTCritSectEnter(&m_CritSect);
        bool const fSeen = m_fGreetingSeen;
        RTCritSectLeave(&m_CritSect);
        if (fSeen)
            break;
        if (RTTimeMilliTS() >= tsDeadline)
            return VERR_TIMEOUT;
        int rc = i_poll(100);
        if (RT_FAILURE(rc))
            return rc;
    }
    return i_execute("qmp_capabilities", NULL /*pszArgsJson*/, NULL /*phReturn*/, cTimeoutMs);
}

int QemuQmp::i_execute(const char *pszCommand, const char *pszArgsJson,
                       RTJSONVAL *phReturn, RTMSINTERVAL cTimeoutMs)
{
    AssertReturn(pszCommand && *pszCommand, VERR_INVALID_PARAMETER);
    if (phReturn)
        *phReturn = NIL_RTJSONVAL;

    RTCritSectEnter(&m_CritSect);
    if (m_hSession == NIL_RTLOCALIPCSESSION)
    {
        RTCritSectLeave(&m_CritSect);
        return VERR_INVALID_STATE;
    }
    if (m_fPending)
    {
        RTCritSectLeave(&m_CritSect);
        return VERR_WRONG_ORDER;
    }

    m_uNextId++;
    m_uPendingId = m_uNextId;
    m_fPending = true;
    m_fPendingDone = false;
    m_rcPending = VINF_SUCCESS;
    m_hPendingReturn = NIL_RTJSONVAL;

    com::Utf8Str strReq;
    if (pszArgsJson && *pszArgsJson)
        strReq.printf("{\"execute\":\"%s\",\"arguments\":%s,\"id\":\"vbox-%u\"}\n",
                      pszCommand, pszArgsJson, m_uPendingId);
    else
        strReq.printf("{\"execute\":\"%s\",\"id\":\"vbox-%u\"}\n", pszCommand, m_uPendingId);

    LogFlow(("QEMU/QMP: >>> %s", strReq.c_str()));
    int rc = RTLocalIpcSessionWrite(m_hSession, strReq.c_str(), strReq.length());
    if (RT_SUCCESS(rc))
    {
        uint64_t const tsDeadline = RTTimeMilliTS() + cTimeoutMs;
        while (!m_fPendingDone)
        {
            if (RTTimeMilliTS() >= tsDeadline)
            {
                rc = VERR_TIMEOUT;
                break;
            }
            rc = i_poll(50);
            if (RT_FAILURE(rc))
                break;
        }
        if (RT_SUCCESS(rc))
        {
            rc = m_rcPending;
            if (RT_SUCCESS(rc) && phReturn)
            {
                *phReturn = m_hPendingReturn;
                m_hPendingReturn = NIL_RTJSONVAL;
            }
        }
    }
    if (RT_FAILURE(rc))
        LogRel(("QEMU/QMP: Command '%s' failed: %Rrc\n", pszCommand, rc));
    if (m_hPendingReturn != NIL_RTJSONVAL)
    {
        RTJsonValueRelease(m_hPendingReturn);
        m_hPendingReturn = NIL_RTJSONVAL;
    }
    m_fPending = false;
    m_fPendingDone = false;
    RTCritSectLeave(&m_CritSect);
    return rc;
}
