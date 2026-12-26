/* $Id$ */
/** @file
 * VirtualBox machine settings to QEMU command line translation for the
 * experimental QEMU x86-on-ARM backend (plan sections 4.6 and 5).
 *
 * Phase 1 scope: RAM/CPU count, q35/pc machine, BIOS boot, IDE/AHCI disks,
 * ISO attach, NAT/slirp, VGA display, serial socket.  Unsupported
 * configurations are rejected with clear errors.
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

#ifndef MAIN_INCLUDED_QemuSettings_h
#define MAIN_INCLUDED_QemuSettings_h
#ifndef RT_WITHOUT_PRAGMA_ONCE
# pragma once
#endif

#include <vector>
#include <VBox/com/string.h>
#include <VBox/com/com.h>

class IMachine;

/**
 * Everything needed to launch and control one QEMU instance.
 */
struct QemuLaunchConfig
{
    com::Utf8Str                strBinary;      /**< QEMU binary to execute. */
    com::Utf8Str                strRuntimeDir;  /**< Private 0700 runtime directory. */
    com::Utf8Str                strQmpSocket;   /**< QMP Unix socket path. */
    com::Utf8Str                strVncSocket;   /**< VNC Unix socket path (empty if disabled). */
    com::Utf8Str                strSerialSocket;/**< Serial Unix socket path (empty if disabled). */
    com::Utf8Str                strPidFile;     /**< QEMU pidfile path. */
    com::Utf8Str                strLogFile;     /**< QEMU -D log file path. */
    com::Utf8Str                strStderrLog;   /**< Captured stderr log path. */
    com::Utf8Str                strMachineType; /**< QEMU machine type (q35/pc). */
    com::Utf8Str                strCpuModel;    /**< QEMU CPU model. */
    com::Utf8Str                strOvmfCode;    /**< OVMF firmware code image (EFI only). */
    com::Utf8Str                strOvmfVars;    /**< Per-VM OVMF variable store (EFI only). */
    std::vector<com::Utf8Str>   aArgs;          /**< Argument vector (excluding argv[0]). */
};

/**
 * Settings translator and backend selection helpers.
 */
class QemuSettings
{
public:
    /**
     * Translates machine settings into a QEMU launch configuration.
     *
     * @returns IPRT status code; on failure *pErrMsg describes the problem.
     * @param   pMachine    The machine to translate.
     * @param   pCfg        Where to store the launch configuration.
     * @param   pErrMsg     Where to store a human readable error on failure.
     */
    static int i_buildLaunchConfig(IMachine *pMachine, QemuLaunchConfig *pCfg, com::Utf8Str *pErrMsg);

    /**
     * Queries the QEMU binary version ("X.Y.Z" from -version output).
     *
     * @returns IPRT status code.
     */
    static int i_queryVersion(const char *pszBinary, com::Utf8Str *pstrVersion, RTMSINTERVAL cTimeoutMs);
};

#endif /* !MAIN_INCLUDED_QemuSettings_h */
