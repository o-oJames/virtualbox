/* $Id$ */
/** @file
 * QEMU x86-on-ARM execution backend implementation.
 *
 * @page pg_main_qemu_backend QEMU x86-on-ARM execution backend
 *
 * Experimental backend that runs x86/x86_64 guests on Apple-silicon hosts
 * using an external QEMU process with TCG acceleration, controlled over QMP
 * on a private Unix socket.  See doc/qemu-x86-on-arm-plan.md and
 * doc/qemu-x86-on-arm-feasibility.md.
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
#include "QemuBackend.h"
#include "QemuStateMachine.h"
#include "ConsoleImpl.h"
#include "Global.h"

#include <iprt/err.h>
#include <iprt/file.h>
#include <iprt/log.h>
#include <iprt/string.h>
#include <iprt/time.h>
#include <VBox/log.h>

#ifndef VBOX_QEMU_MIN_VERSION
# define VBOX_QEMU_MIN_VERSION          "9.0.0"
#endif
#ifndef VBOX_QEMU_MAX_TESTED_VERSION
# define VBOX_QEMU_MAX_TESTED_VERSION   "11.2.0"
#endif

/** How long to wait for the QMP socket to appear after launch. */
#define QEMU_QMP_CONNECT_TIMEOUT_MS     30000
/** Default timeout for a single QMP command. */
#define QEMU_QMP_COMMAND_TIMEOUT_MS     10000
/** How long to wait for an ACPI shutdown before forcing quit. */
#define QEMU_ACPI_SHUTDOWN_TIMEOUT_MS   30000

QemuBackend::QemuBackend()
    : m_pConsole(NULL)
    , m_hMonitor(NIL_RTTHREAD)
    , m_fMonitorStarted(false)
    , m_fStopMonitor(false)
    , m_fStopping(false)
    , m_fShutdownExpected(false)
    , m_fTerminationNotified(false)
{
}

QemuBackend::~QemuBackend()
{
    i_uninit();
}

int QemuBackend::i_init(Console *pConsole)
{
    AssertPtrReturn(pConsole, VERR_INVALID_POINTER);
    m_pConsole = pConsole;
    return VINF_SUCCESS;
}

void QemuBackend::i_uninit()
{
    m_fStopMonitor = true;
    if (m_fMonitorStarted)
    {
        RTThreadWait(m_hMonitor, 10000, NULL);
        m_fMonitorStarted = false;
        m_hMonitor = NIL_RTTHREAD;
    }
    com::Utf8Str strErrMsg;
    i_stopProcess(false /*fAcpiFirst*/);
    m_Qmp.i_close();
    m_Process.i_closeStderr();
    i_cleanupRuntimeFiles();
    m_pConsole = NULL;
}

/*static*/ int QemuBackend::i_parseVersion(const char *pszVersion, uint32_t *puMajor, uint32_t *puMinor, uint32_t *puMicro)
{
    *puMajor = *puMinor = *puMicro = 0;
    const char *psz = pszVersion;
    for (unsigned i = 0; i < 3; i++)
    {
        char *pszNext = NULL;
        uint32_t u = 0;
        int rc = RTStrToUInt32Ex(psz, &pszNext, 10, &u);
        if (RT_FAILURE(rc) && rc != VERR_NO_DIGITS)
            return rc;
        if (i == 0)
            *puMajor = u;
        else if (i == 1)
            *puMinor = u;
        else
            *puMicro = u;
        if (!pszNext || *pszNext != '.')
            break;
        psz = pszNext + 1;
    }
    return VINF_SUCCESS;
}

int QemuBackend::i_powerUp(IMachine *pMachine, bool fStartPaused, com::Utf8Str *pErrMsg)
{
    AssertPtrReturn(pMachine, VERR_INVALID_POINTER);
    AssertPtrReturn(pErrMsg, VERR_INVALID_POINTER);
    AssertReturn(!m_Process.i_isRunning(), VERR_ALREADY_EXISTS);
    pErrMsg->setNull();

    m_fStopping = false;
    m_fShutdownExpected = false;
    m_fTerminationNotified = false;
    m_fStopMonitor = false;

    /*
     * Translate settings and validate the QEMU binary version.
     */
    int rc = QemuSettings::i_buildLaunchConfig(pMachine, &m_Cfg, pErrMsg);
    if (RT_FAILURE(rc))
        return rc;

    com::Utf8Str strVersion;
    rc = QemuSettings::i_queryVersion(m_Cfg.strBinary.c_str(), &strVersion, 15000);
    if (RT_FAILURE(rc))
    {
        pErrMsg->printf("Cannot execute QEMU binary '%s' (%Rrc)", m_Cfg.strBinary.c_str(), rc);
        return rc;
    }
    uint32_t uMajor = 0, uMinor = 0, uMicro = 0;
    uint32_t uMinMajor = 0, uMinMinor = 0, uMinMicro = 0;
    uint32_t uMaxMajor = 0, uMaxMinor = 0, uMaxMicro = 0;
    i_parseVersion(strVersion.c_str(), &uMajor, &uMinor, &uMicro);
    i_parseVersion(VBOX_QEMU_MIN_VERSION, &uMinMajor, &uMinMinor, &uMinMicro);
    i_parseVersion(VBOX_QEMU_MAX_TESTED_VERSION, &uMaxMajor, &uMaxMinor, &uMaxMicro);
    if (   uMajor < uMinMajor
        || (uMajor == uMinMajor && uMinor < uMinMinor)
        || (uMajor == uMinMajor && uMinor == uMinMinor && uMicro < uMinMicro))
    {
        pErrMsg->printf("QEMU version %s is too old (minimum %s)", strVersion.c_str(), VBOX_QEMU_MIN_VERSION);
        return VERR_NOT_SUPPORTED;
    }
    if (   uMajor > uMaxMajor
        || (uMajor == uMaxMajor && uMinor > uMaxMinor)
        || (uMajor == uMaxMajor && uMinor == uMaxMinor && uMicro > uMaxMicro))
        LogRel(("QEMU: Version %s is newer than the max tested version %s; proceed with caution\n",
                strVersion.c_str(), VBOX_QEMU_MAX_TESTED_VERSION));
    LogRel(("QEMU: Using %s version %s (machine %s, cpu %s)\n",
            m_Cfg.strBinary.c_str(), strVersion.c_str(), m_Cfg.strMachineType.c_str(), m_Cfg.strCpuModel.c_str()));

    /*
     * Remove stale runtime files from a previous run (QEMU refuses to bind
     * a Unix socket whose path already exists).
     */
    i_cleanupRuntimeFiles();

    /*
     * Log the argument vector for diagnostics (plan section 10.7).
     */
    com::Utf8Str strArgvLog = com::Utf8StrFmt("%s/qemu-argv.log", m_Cfg.strRuntimeDir.c_str());
    RTFILE hArgvLog = NIL_RTFILE;
    if (RT_SUCCESS(RTFileOpen(&hArgvLog, strArgvLog.c_str(),
                              RTFILE_O_CREATE_REPLACE | RTFILE_O_WRITE | RTFILE_O_DENY_NONE)))
    {
        RTFileWrite(hArgvLog, m_Cfg.strBinary.c_str(), m_Cfg.strBinary.length(), NULL);
        RTFileWrite(hArgvLog, "\n", 1, NULL);
        for (size_t i = 0; i < m_Cfg.aArgs.size(); i++)
        {
            RTFileWrite(hArgvLog, m_Cfg.aArgs[i].c_str(), m_Cfg.aArgs[i].length(), NULL);
            RTFileWrite(hArgvLog, "\n", 1, NULL);
        }
        RTFileClose(hArgvLog);
    }

    /*
     * Launch.
     */
    rc = m_Process.i_launch(m_Cfg.strBinary.c_str(), m_Cfg.aArgs, m_Cfg.strStderrLog.c_str());
    if (RT_FAILURE(rc))
    {
        pErrMsg->printf("Failed to launch QEMU '%s' (%Rrc)", m_Cfg.strBinary.c_str(), rc);
        return rc;
    }

    /*
     * Connect QMP and negotiate.  Pump stderr while waiting so early QEMU
     * failures end up in the log, and bail out promptly if QEMU dies.
     */
    uint64_t const tsConnectDeadline = RTTimeMilliTS() + QEMU_QMP_CONNECT_TIMEOUT_MS;
    for (;;)
    {
        rc = m_Qmp.i_connect(m_Cfg.strQmpSocket.c_str(), 500);
        if (RT_SUCCESS(rc))
            break;
        m_Process.i_pumpStderr();
        m_Process.i_wait(0, NULL); /* refresh liveness */
        if (!m_Process.i_isRunning())
        {
            pErrMsg->printf("QEMU exited during startup (see qemu-stderr.log in '%s')", m_Cfg.strRuntimeDir.c_str());
            rc = VERR_GENERAL_FAILURE;
            break;
        }
        if (RTTimeMilliTS() >= tsConnectDeadline)
        {
            rc = VERR_TIMEOUT;
            break;
        }
    }
    if (RT_SUCCESS(rc))
        rc = m_Qmp.i_negotiate(QEMU_QMP_COMMAND_TIMEOUT_MS);
    if (RT_FAILURE(rc))
    {
        pErrMsg->printf("Failed to connect to the QEMU QMP socket (%Rrc)", rc);
        i_stopProcess(false /*fAcpiFirst*/);
        m_Process.i_closeStderr();
        return rc;
    }

    /*
     * Honor powerUpPaused: QEMU starts running by default.
     */
    RTJSONVAL hStatus = NIL_RTJSONVAL;
    rc = m_Qmp.i_execute("query-status", NULL, &hStatus, QEMU_QMP_COMMAND_TIMEOUT_MS);
    if (RT_SUCCESS(rc))
    {
        QEMUVMSTATUS enmStatus = QemuStateMachine::i_queryStatus(hStatus);
        if (fStartPaused && enmStatus == QEMUVMSTATUS_RUNNING)
            rc = m_Qmp.i_execute("stop", NULL, NULL, QEMU_QMP_COMMAND_TIMEOUT_MS);
        else if (!fStartPaused && enmStatus == QEMUVMSTATUS_PAUSED)
            rc = m_Qmp.i_execute("cont", NULL, NULL, QEMU_QMP_COMMAND_TIMEOUT_MS);
        else if (enmStatus != QEMUVMSTATUS_RUNNING && enmStatus != QEMUVMSTATUS_PAUSED)
            rc = VERR_INVALID_STATE;
    }
    if (hStatus != NIL_RTJSONVAL)
        RTJsonValueRelease(hStatus);
    if (RT_FAILURE(rc))
    {
        pErrMsg->printf("QEMU did not reach a usable run state (%Rrc)", rc);
        i_stopProcess(false /*fAcpiFirst*/);
        m_Qmp.i_close();
        m_Process.i_closeStderr();
        return rc;
    }

    /*
     * Start the monitor thread (QMP events + process liveness + stderr).
     */
    rc = RTThreadCreate(&m_hMonitor, i_monitorThread, this, 0, RTTHREADTYPE_MAIN_WORKER,
                        RTTHREADFLAGS_WAITABLE, "QemuMon");
    if (RT_FAILURE(rc))
    {
        pErrMsg->printf("Failed to create the QEMU monitor thread (%Rrc)", rc);
        i_stopProcess(false /*fAcpiFirst*/);
        m_Qmp.i_close();
        m_Process.i_closeStderr();
        return rc;
    }
    m_fMonitorStarted = true;

    LogRel(("QEMU: VM is up (runtime dir '%s')\n", m_Cfg.strRuntimeDir.c_str()));
    return VINF_SUCCESS;
}

int QemuBackend::i_stopProcess(bool fAcpiFirst)
{
    if (!m_Process.i_isRunning())
        return VINF_SUCCESS;

    if (fAcpiFirst && m_Qmp.i_isConnected())
    {
        int rc = m_Qmp.i_execute("system_powerdown", NULL, NULL, QEMU_QMP_COMMAND_TIMEOUT_MS);
        if (RT_SUCCESS(rc))
        {
            rc = m_Process.i_wait(QEMU_ACPI_SHUTDOWN_TIMEOUT_MS, NULL);
            if (rc != VERR_TIMEOUT)
                return VINF_SUCCESS;
            LogRel(("QEMU: ACPI shutdown timed out, forcing quit\n"));
        }
    }
    if (m_Qmp.i_isConnected())
        m_Qmp.i_execute("quit", NULL, NULL, 5000);
    int rc = m_Process.i_wait(10000, NULL);
    if (rc == VERR_TIMEOUT)
        rc = m_Process.i_terminate();
    return rc;
}

void QemuBackend::i_cleanupRuntimeFiles()
{
    if (m_Cfg.strQmpSocket.isNotEmpty())
        RTFileDelete(m_Cfg.strQmpSocket.c_str());
    if (m_Cfg.strVncSocket.isNotEmpty())
        RTFileDelete(m_Cfg.strVncSocket.c_str());
    if (m_Cfg.strSerialSocket.isNotEmpty())
        RTFileDelete(m_Cfg.strSerialSocket.c_str());
    if (m_Cfg.strPidFile.isNotEmpty())
        RTFileDelete(m_Cfg.strPidFile.c_str());
}

int QemuBackend::i_powerDown(com::Utf8Str *pErrMsg)
{
    m_fStopping = true;
    int rc = i_stopProcess(true /*fAcpiFirst*/);
    if (RT_FAILURE(rc) && pErrMsg)
        pErrMsg->printf("Failed to stop QEMU cleanly (%Rrc)", rc);

    m_fStopMonitor = true;
    if (m_fMonitorStarted)
    {
        RTThreadWait(m_hMonitor, 10000, NULL);
        m_fMonitorStarted = false;
        m_hMonitor = NIL_RTTHREAD;
    }
    m_Qmp.i_close();
    m_Process.i_pumpStderr();
    m_Process.i_closeStderr();
    i_cleanupRuntimeFiles();
    LogRel(("QEMU: VM powered down\n"));
    return VINF_SUCCESS;
}

int QemuBackend::i_pause()
{
    AssertReturn(m_Process.i_isRunning(), VERR_INVALID_STATE);
    return m_Qmp.i_execute("stop", NULL, NULL, QEMU_QMP_COMMAND_TIMEOUT_MS);
}

int QemuBackend::i_resume()
{
    AssertReturn(m_Process.i_isRunning(), VERR_INVALID_STATE);
    return m_Qmp.i_execute("cont", NULL, NULL, QEMU_QMP_COMMAND_TIMEOUT_MS);
}

int QemuBackend::i_reset()
{
    AssertReturn(m_Process.i_isRunning(), VERR_INVALID_STATE);
    return m_Qmp.i_execute("system_reset", NULL, NULL, QEMU_QMP_COMMAND_TIMEOUT_MS);
}

int QemuBackend::i_powerButton()
{
    AssertReturn(m_Process.i_isRunning(), VERR_INVALID_STATE);
    return m_Qmp.i_execute("system_powerdown", NULL, NULL, QEMU_QMP_COMMAND_TIMEOUT_MS);
}

void QemuBackend::i_dispatchEvent(RTJSONVAL hEvent)
{
    RTJSONVAL hName = NIL_RTJSONVAL;
    if (RT_FAILURE(RTJsonValueQueryByName(hEvent, "event", &hName)))
        return;
    if (RTJsonValueGetType(hName) != RTJSONVALTYPE_STRING)
    {
        RTJsonValueRelease(hName);
        return;
    }
    const char *pszName = RTJsonValueGetString(hName);
    switch (QemuStateMachine::i_parseEvent(pszName))
    {
        case QEMUEVENTACTION_SHUTDOWN_EXPECTED:
            LogRel(("QEMU: Guest initiated shutdown (%s)\n", pszName));
            m_fShutdownExpected = true;
            break;
        case QEMUEVENTACTION_STOPPED:
            LogFlow(("QEMU: Execution stopped\n"));
            break;
        case QEMUEVENTACTION_RESUMED:
            LogFlow(("QEMU: Execution resumed\n"));
            break;
        case QEMUEVENTACTION_RESET:
            LogRel(("QEMU: Guest reset\n"));
            break;
        default:
            break;
    }
    RTJsonValueRelease(hName);
}

/*static*/ DECLCALLBACK(int) QemuBackend::i_monitorThread(RTTHREAD hThread, void *pvUser)
{
    QemuBackend *pThis = (QemuBackend *)pvUser;
    AssertPtrReturn(pThis, VERR_INVALID_POINTER);
    VirtualBoxBase::initializeComForThread();
    RTThreadUserSignal(hThread);
    pThis->i_monitorLoop();
    return VINF_SUCCESS;
}

void QemuBackend::i_monitorLoop()
{
    while (!m_fStopMonitor)
    {
        /* Fold QEMU stderr into the VM log. */
        m_Process.i_pumpStderr();

        /* Pump QMP events. */
        int rc = m_Qmp.i_poll(50);
        if (RT_FAILURE(rc))
        {
            LogRel(("QEMU: QMP connection lost (%Rrc)\n", rc));
            if (m_Process.i_isRunning())
                m_Process.i_terminate();
            break;
        }
        RTJSONVAL hEvent;
        while ((hEvent = m_Qmp.i_nextEvent()) != NIL_RTJSONVAL)
        {
            i_dispatchEvent(hEvent);
            RTJsonValueRelease(hEvent);
        }

        /* Process liveness. */
        rc = m_Process.i_wait(0, NULL);
        if (rc != VERR_TIMEOUT)
            break;
    }

    /* Drain anything left in the stderr pipe. */
    for (unsigned i = 0; i < 16; i++)
        if (RT_FAILURE(m_Process.i_pumpStderr()))
            break;

    /*
     * Notify Console about termination unless a power down is already in
     * progress (it owns the state transition in that case).
     */
    if (!m_fStopping && !m_fTerminationNotified && m_pConsole)
    {
        m_fTerminationNotified = true;
        m_pConsole->i_onQemuTerminated(m_fShutdownExpected);
    }
}
