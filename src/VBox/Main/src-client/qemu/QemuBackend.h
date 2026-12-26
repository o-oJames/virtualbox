/* $Id$ */
/** @file
 * Experimental QEMU x86-on-ARM execution backend (plan Phase 1).
 *
 * Runs an external QEMU process (TCG, no HVF) per VM and controls it over
 * QMP on a private Unix socket.  The backend is selected via ExtraData
 * (VBoxInternal2/QEMU/Enabled) and is intentionally separate from the
 * IEM-based x86-on-ARM path.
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

#ifndef MAIN_INCLUDED_QemuBackend_h
#define MAIN_INCLUDED_QemuBackend_h
#ifndef RT_WITHOUT_PRAGMA_ONCE
# pragma once
#endif

#include "QemuProcess.h"
#include "QemuQmp.h"
#include "QemuSettings.h"

#include <iprt/critsect.h>
#include <iprt/thread.h>

class Console;
class IMachine;

/**
 * QEMU execution backend instance (one per running Console).
 *
 * Lifecycle: i_init() at Console creation, i_powerUp() from the power-up
 * thread, power operations from COM worker threads, i_powerDown()/i_uninit()
 * for teardown.  A monitor thread watches QMP events and process liveness
 * and notifies Console about unexpected termination (crash detection).
 */
class QemuBackend
{
public:
    QemuBackend();
    ~QemuBackend();

    int i_init(Console *pConsole);
    void i_uninit();

    /**
     * Launches QEMU, connects QMP and starts the monitor thread.
     *
     * @returns IPRT status code; *pErrMsg describes failures.
     */
    int i_powerUp(IMachine *pMachine, bool fStartPaused, com::Utf8Str *pErrMsg);

    /**
     * Stops QEMU (ACPI powerdown, then quit, then terminate) and cleans up.
     */
    int i_powerDown(com::Utf8Str *pErrMsg);

    int i_pause();
    int i_resume();
    int i_reset();
    int i_powerButton();

    bool i_isRunning() const { return m_Process.i_isRunning(); }

private:
    static DECLCALLBACK(int) i_monitorThread(RTTHREAD hThread, void *pvUser);
    void i_monitorLoop();
    void i_dispatchEvent(RTJSONVAL hEvent);
    int i_stopProcess(bool fAcpiFirst);
    void i_cleanupRuntimeFiles();
    static int i_parseVersion(const char *pszVersion, uint32_t *puMajor, uint32_t *puMinor, uint32_t *puMicro);

    Console            *m_pConsole;
    QemuProcess         m_Process;
    QemuQmp             m_Qmp;
    QemuLaunchConfig    m_Cfg;
    RTTHREAD            m_hMonitor;
    bool                m_fMonitorStarted;
    volatile bool       m_fStopMonitor;
    volatile bool       m_fStopping;
    volatile bool       m_fShutdownExpected;
    volatile bool       m_fTerminationNotified;
};

#endif /* !MAIN_INCLUDED_QemuBackend_h */
