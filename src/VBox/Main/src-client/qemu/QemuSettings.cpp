/* $Id$ */
/** @file
 * Machine settings to QEMU command line translation implementation.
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
#include "QemuSettings.h"
#include "Global.h"

#include <iprt/ctype.h>
#include <iprt/env.h>
#include <iprt/dir.h>
#include <iprt/err.h>
#include <iprt/file.h>
#include <iprt/handle.h>
#include <iprt/log.h>
#include <iprt/path.h>
#include <iprt/pipe.h>
#include <iprt/process.h>
#include <iprt/string.h>
#include <iprt/thread.h>
#include <iprt/time.h>
#include <VBox/log.h>
#include <VBox/com/array.h>
#include <VBox/com/guid.h>

#include <map>

using namespace com;

#ifndef VBOX_PATH_QEMU_SYSTEM_X86_64
# define VBOX_PATH_QEMU_SYSTEM_X86_64 "qemu-system-x86_64"
#endif

/** Maximum length of a Unix socket path we are willing to use (sun_path). */
#define QEMU_MAX_SOCKET_PATH_LEN    100

/**
 * Rejects the configuration with a formatted error message.
 */
static int i_reject(com::Utf8Str *pErrMsg, const char *pszFmt, ...)
{
    va_list va;
    va_start(va, pszFmt);
    pErrMsg->printfV(pszFmt, va);
    va_end(va);
    LogRel(("QEMU/settings: %s\n", pErrMsg->c_str()));
    return VERR_NOT_SUPPORTED;
}

/**
 * Appends an argument to the vector.
 */
static void i_arg(QemuLaunchConfig *pCfg, const char *pszArg)
{
    pCfg->aArgs.push_back(com::Utf8Str(pszArg));
}

/**
 * Appends a formatted argument to the vector.
 */
static void i_argFmt(QemuLaunchConfig *pCfg, const char *pszFmt, ...)
{
    com::Utf8Str str;
    va_list va;
    va_start(va, pszFmt);
    str.printfV(pszFmt, va);
    va_end(va);
    pCfg->aArgs.push_back(str);
}

/**
 * Maps a VirtualBox medium format name to a QEMU block driver name.
 *
 * @returns Pointer to a static string, or NULL if unsupported.
 */
static const char *i_mapMediumFormat(const char *pszFormat)
{
    if (!RTStrICmp(pszFormat, "RAW"))
        return "raw";
    if (!RTStrICmp(pszFormat, "VDI"))
        return "vdi";
    if (!RTStrICmp(pszFormat, "VMDK"))
        return "vmdk";
    if (!RTStrICmp(pszFormat, "VHD"))
        return "vpc";
    if (!RTStrICmp(pszFormat, "VHDX"))
        return "vhdx";
    return NULL;
}

/**
 * Maps a VirtualBox network adapter type to a QEMU device model.
 *
 * @returns Pointer to a static string, or NULL if unsupported.
 */
static const char *i_mapAdapterType(NetworkAdapterType_T enmType)
{
    switch (enmType)
    {
        case NetworkAdapterType_Am79C970A:
        case NetworkAdapterType_Am79C973:
        case NetworkAdapterType_Am79C960:
            return "pcnet";
        case NetworkAdapterType_I82540EM:
        case NetworkAdapterType_I82543GC:
            return "e1000";
        case NetworkAdapterType_I82545EM:
        case NetworkAdapterType_I82583V:
        case NetworkAdapterType_I82574:
            return "e1000e";
        case NetworkAdapterType_Virtio:
            return "virtio-net-pci";
        default:
            return NULL;
    }
}

/*static*/ int QemuSettings::i_buildLaunchConfig(IMachine *pMachine, QemuLaunchConfig *pCfg, com::Utf8Str *pErrMsg)
{
    AssertPtrReturn(pMachine, VERR_INVALID_POINTER);
    AssertPtrReturn(pCfg, VERR_INVALID_POINTER);
    AssertPtrReturn(pErrMsg, VERR_INVALID_POINTER);
    pErrMsg->setNull();

    ComPtr<IVirtualBox> pVirtualBox;
    HRESULT hrc = pMachine->COMGETTER(Parent)(pVirtualBox.asOutParam());
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;

    /*
     * Reject configurations the prototype cannot represent faithfully.
     */
    ComPtr<ISnapshot> pCurrentSnapshot;
    hrc = pMachine->COMGETTER(CurrentSnapshot)(pCurrentSnapshot.asOutParam());
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    if (!pCurrentSnapshot.isNull())
        return i_reject(pErrMsg, "Snapshots are not supported by the QEMU backend yet");

    ComPtr<IFirmwareSettings> pFirmwareSettings;
    hrc = pMachine->COMGETTER(FirmwareSettings)(pFirmwareSettings.asOutParam());
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    FirmwareType_T enmFirmware = FirmwareType_BIOS;
    hrc = pFirmwareSettings->COMGETTER(FirmwareType)(&enmFirmware);
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    if (enmFirmware != FirmwareType_BIOS)
        return i_reject(pErrMsg, "EFI firmware is not supported by the QEMU backend yet (BIOS only)");

    /*
     * QEMU binary selection: ExtraData override, build default, PATH.
     */
    com::Utf8Str strBinary;
    if (!Global::i_getQemuExtra(pMachine, QEMU_EXTRADATA_PATH, &strBinary))
        strBinary = VBOX_PATH_QEMU_SYSTEM_X86_64;
    if ((strBinary.c_str()[0] == '/'))
    {
        if (!RTFileExists(strBinary.c_str()))
            return i_reject(pErrMsg, "QEMU binary '%s' does not exist (set VBoxInternal2/QEMU/Path)",
                            strBinary.c_str());
    }
    pCfg->strBinary = strBinary;

    /*
     * Private runtime directory next to the machine settings file.
     */
    Bstr bstrSettingsFile;
    hrc = pMachine->COMGETTER(SettingsFilePath)(bstrSettingsFile.asOutParam());
    if (FAILED(hrc) || bstrSettingsFile.isEmpty())
        return i_reject(pErrMsg, "Cannot determine the machine settings file path");
    char szRuntimeDir[RTPATH_MAX];
    int vrc = RTStrCopy(szRuntimeDir, sizeof(szRuntimeDir), com::Utf8Str(bstrSettingsFile).c_str());
    AssertRCReturn(vrc, vrc);
    RTPathStripFilename(szRuntimeDir);
    vrc = RTPathAppend(szRuntimeDir, sizeof(szRuntimeDir), "qemu-runtime");
    AssertRCReturn(vrc, vrc);
    com::Utf8Str strRuntimeDir(szRuntimeDir);
    vrc = RTDirCreateFullPath(strRuntimeDir.c_str(), 0700);
    if (RT_FAILURE(vrc))
        return i_reject(pErrMsg, "Failed to create runtime directory '%s' (%Rrc)", strRuntimeDir.c_str(), vrc);
    pCfg->strRuntimeDir = strRuntimeDir;

    pCfg->strQmpSocket    = com::Utf8StrFmt("%s/qmp.sock",    strRuntimeDir.c_str());
    pCfg->strVncSocket    = com::Utf8StrFmt("%s/vnc.sock",    strRuntimeDir.c_str());
    pCfg->strSerialSocket = com::Utf8StrFmt("%s/serial.sock", strRuntimeDir.c_str());
    pCfg->strPidFile      = com::Utf8StrFmt("%s/qemu.pid",    strRuntimeDir.c_str());
    pCfg->strLogFile      = com::Utf8StrFmt("%s/qemu.log",    strRuntimeDir.c_str());
    pCfg->strStderrLog    = com::Utf8StrFmt("%s/qemu-stderr.log", strRuntimeDir.c_str());
    if (   pCfg->strQmpSocket.length()    > QEMU_MAX_SOCKET_PATH_LEN
        || pCfg->strVncSocket.length()    > QEMU_MAX_SOCKET_PATH_LEN
        || pCfg->strSerialSocket.length() > QEMU_MAX_SOCKET_PATH_LEN)
        return i_reject(pErrMsg, "Runtime directory path '%s' is too long for Unix sockets", strRuntimeDir.c_str());

    /*
     * Machine basics.
     */
    Bstr bstrName;
    hrc = pMachine->COMGETTER(Name)(bstrName.asOutParam());
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    Bstr bstrUuid;
    hrc = pMachine->COMGETTER(Id)(bstrUuid.asOutParam());
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    ULONG ulMemMB = 0;
    hrc = pMachine->COMGETTER(MemorySize)(&ulMemMB);
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    ULONG cCpus = 0;
    hrc = pMachine->COMGETTER(CPUCount)(&cCpus);
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    if (ulMemMB == 0 || cCpus == 0)
        return i_reject(pErrMsg, "Invalid RAM (%u MB) or CPU count (%u)", ulMemMB, cCpus);

    ComPtr<IPlatform> pPlatform;
    hrc = pMachine->COMGETTER(Platform)(pPlatform.asOutParam());
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    ChipsetType_T enmChipset = ChipsetType_PIIX3;
    hrc = pPlatform->COMGETTER(ChipsetType)(&enmChipset);
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;

    com::Utf8Str strMachine;
    if (!Global::i_getQemuExtra(pMachine, QEMU_EXTRADATA_MACHINE, &strMachine))
        strMachine = enmChipset == ChipsetType_ICH9 ? "q35" : "pc";
    if (   !strMachine.equals("q35")
        && !strMachine.equals("pc"))
        return i_reject(pErrMsg, "Unsupported QEMU machine type '%s' (use q35 or pc)", strMachine.c_str());
    pCfg->strMachineType = strMachine;

    com::Utf8Str strCpuModel;
    if (!Global::i_getQemuExtra(pMachine, QEMU_EXTRADATA_CPU_MODEL, &strCpuModel))
        strCpuModel = "max";
    pCfg->strCpuModel = strCpuModel;

    BOOL fRtcUtc = TRUE;
    pPlatform->COMGETTER(RTCUseUTC)(&fRtcUtc);

    i_argFmt(pCfg, "-name");
    i_arg(pCfg, com::Utf8Str(bstrName).c_str());
    i_arg(pCfg, "-uuid");
    i_arg(pCfg, com::Utf8Str(bstrUuid).c_str());
    i_arg(pCfg, "-machine");
    i_arg(pCfg, strMachine.c_str());
    /* TCG only: no HVF for x86 guests on Apple Silicon, and no thread=multi
     * (QEMU silently falls back to single-threaded TCG for x86-on-ARM). */
    i_arg(pCfg, "-accel");
    i_arg(pCfg, "tcg");
    i_arg(pCfg, "-cpu");
    i_arg(pCfg, strCpuModel.c_str());
    i_argFmt(pCfg, "-smp");
    i_argFmt(pCfg, "%u", cCpus);
    i_arg(pCfg, "-m");
    i_argFmt(pCfg, "%u", ulMemMB);
    i_arg(pCfg, "-rtc");
    i_arg(pCfg, fRtcUtc ? "base=utc" : "base=localtime");

    /*
     * Storage controllers and media.
     */
    com::SafeIfaceArray<IStorageController> aControllers;
    hrc = pMachine->COMGETTER(StorageControllers)(ComSafeArrayAsOutParam(aControllers));
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    std::map<com::Utf8Str, com::Utf8Str> mapCtrlId;   /* controller name -> QEMU device id */
    for (size_t i = 0; i < aControllers.size(); i++)
    {
        Bstr bstrCtrlName;
        aControllers[i]->COMGETTER(Name)(bstrCtrlName.asOutParam());
        StorageBus_T enmBus = StorageBus_Null;
        aControllers[i]->COMGETTER(Bus)(&enmBus);
        com::Utf8Str strCtrlName(bstrCtrlName);
        com::Utf8Str strId;
        if (enmBus == StorageBus_IDE)
            strId = com::Utf8StrFmt("ide%zu", i);
        else if (enmBus == StorageBus_SATA)
            strId = com::Utf8StrFmt("ahci%zu", i);
        else
            return i_reject(pErrMsg, "Storage controller '%s': only IDE and SATA/AHCI buses are supported",
                            strCtrlName.c_str());
        i_arg(pCfg, "-device");
        if (enmBus == StorageBus_IDE)
            i_argFmt(pCfg, "piix3-ide,id=%s", strId.c_str());
        else
            i_argFmt(pCfg, "ahci,id=%s", strId.c_str());
        mapCtrlId[strCtrlName] = strId;
    }

    /* Boot order: assign bootindex to the first attachment of each type. */
    DeviceType_T aenmBootOrder[4];
    for (ULONG pos = 1; pos <= 4; pos++)
    {
        aenmBootOrder[pos - 1] = DeviceType_Null;
        pMachine->GetBootOrder(pos, &aenmBootOrder[pos - 1]);
    }

    com::SafeIfaceArray<IMediumAttachment> aAttachments;
    hrc = pMachine->COMGETTER(MediumAttachments)(ComSafeArrayAsOutParam(aAttachments));
    if (FAILED(hrc))
        return VERR_GENERAL_FAILURE;
    bool afBootAssigned[4] = { false, false, false, false };
    unsigned cDrives = 0;
    for (size_t i = 0; i < aAttachments.size(); i++)
    {
        DeviceType_T enmType = DeviceType_Null;
        aAttachments[i]->COMGETTER(Type)(&enmType);
        if (enmType != DeviceType_HardDisk && enmType != DeviceType_DVD)
            continue; /* floppies etc. are ignored in phase 1 */

        Bstr bstrCtrlName;
        aAttachments[i]->COMGETTER(Controller)(bstrCtrlName.asOutParam());
        com::Utf8Str strCtrlName(bstrCtrlName);
        std::map<com::Utf8Str, com::Utf8Str>::iterator itCtrl = mapCtrlId.find(strCtrlName);
        if (itCtrl == mapCtrlId.end())
            return i_reject(pErrMsg, "Attachment on unknown controller '%s'", strCtrlName.c_str());
        LONG lPort = 0;
        aAttachments[i]->COMGETTER(Port)(&lPort);
        LONG lDevice = 0;
        aAttachments[i]->COMGETTER(Device)(&lDevice);

        ComPtr<IMedium> pMedium;
        aAttachments[i]->COMGETTER(Medium)(pMedium.asOutParam());
        if (pMedium.isNull())
            return i_reject(pErrMsg, "Empty %s attachment on '%s' port %ld is not supported",
                            enmType == DeviceType_DVD ? "DVD" : "disk", strCtrlName.c_str(), lPort);
        ComPtr<IMedium> pParent;
        pMedium->COMGETTER(Parent)(pParent.asOutParam());
        if (!pParent.isNull())
            return i_reject(pErrMsg, "Differencing media are not supported by the QEMU backend yet");
        Bstr bstrLocation;
        pMedium->COMGETTER(Location)(bstrLocation.asOutParam());
        com::Utf8Str strLocation(bstrLocation);
        if (strLocation.isEmpty() || (strLocation.c_str()[0] != '/'))
            return i_reject(pErrMsg, "Medium location '%s' must be an absolute file path", strLocation.c_str());
        if (!RTFileExists(strLocation.c_str()))
            return i_reject(pErrMsg, "Medium file '%s' does not exist", strLocation.c_str());
        ComPtr<IMediumFormat> pFormat;
        pMedium->COMGETTER(MediumFormat)(pFormat.asOutParam());
        Bstr bstrFormat;
        if (!pFormat.isNull())
            pFormat->COMGETTER(Name)(bstrFormat.asOutParam());
        const char *pszDrv = i_mapMediumFormat(com::Utf8Str(bstrFormat).c_str());
        if (!pszDrv)
            return i_reject(pErrMsg, "Medium format '%ls' is not supported by the QEMU backend",
                            bstrFormat.raw());
        BOOL fReadOnly = FALSE;
        pMedium->COMGETTER(ReadOnly)(&fReadOnly);

        /* bootindex from the machine boot order (first match wins). */
        int iBootIndex = -1;
        for (ULONG pos = 0; pos < 4; pos++)
            if (   !afBootAssigned[pos]
                && aenmBootOrder[pos] == enmType)
            {
                iBootIndex = (int)pos;
                afBootAssigned[pos] = true;
                break;
            }

        com::Utf8Str strDriveId = com::Utf8StrFmt("drv%u", cDrives++);
        i_arg(pCfg, "-drive");
        i_argFmt(pCfg, "if=none,id=%s,file=%s,format=%s%s", strDriveId.c_str(), strLocation.c_str(), pszDrv,
                 (enmType == DeviceType_DVD || fReadOnly) ? ",readonly=on" : "");
        i_arg(pCfg, "-device");
        com::Utf8Str strDev;
        if (enmType == DeviceType_DVD)
            strDev = com::Utf8StrFmt("ide-cd,drive=%s", strDriveId.c_str());
        else
            strDev = com::Utf8StrFmt("ide-hd,drive=%s", strDriveId.c_str());
        if (itCtrl->second.startsWith("ahci"))
        {
            if (lDevice != 0)
                return i_reject(pErrMsg, "AHCI attachments must use device 0 (port %ld device %ld)", lPort, lDevice);
            strDev.append(com::Utf8StrFmt(",bus=%s.%ld", itCtrl->second.c_str(), lPort));
        }
        else
            strDev.append(com::Utf8StrFmt(",bus=%s.%ld,unit=%ld", itCtrl->second.c_str(), lPort, lDevice));
        if (iBootIndex >= 0)
            strDev.append(com::Utf8StrFmt(",bootindex=%d", iBootIndex));
        i_arg(pCfg, strDev.c_str());
    }

    /*
     * Network adapters: NAT/slirp only in phase 1.
     */
    unsigned cNetDevs = 0;
    for (ULONG slot = 0; slot < 8; slot++)
    {
        ComPtr<INetworkAdapter> pAdapter;
        hrc = pMachine->GetNetworkAdapter(slot, pAdapter.asOutParam());
        if (FAILED(hrc) || pAdapter.isNull())
            break;
        BOOL fEnabled = FALSE;
        pAdapter->COMGETTER(Enabled)(&fEnabled);
        if (!fEnabled)
            continue;
        NetworkAttachmentType_T enmAttachment = NetworkAttachmentType_Null;
        pAdapter->COMGETTER(AttachmentType)(&enmAttachment);
        if (enmAttachment == NetworkAttachmentType_Null)
            continue;
        if (enmAttachment != NetworkAttachmentType_NAT)
            return i_reject(pErrMsg, "Network adapter %u: only NAT (slirp) attachment is supported", slot);
        NetworkAdapterType_T enmAdapterType = NetworkAdapterType_Null;
        pAdapter->COMGETTER(AdapterType)(&enmAdapterType);
        const char *pszModel = i_mapAdapterType(enmAdapterType);
        if (!pszModel)
            return i_reject(pErrMsg, "Network adapter %u: unsupported adapter type", slot);
        Bstr bstrMac;
        pAdapter->COMGETTER(MACAddress)(bstrMac.asOutParam());
        com::Utf8Str strMac(bstrMac);
        /* VirtualBox stores MACs without separators; QEMU wants colon notation. */
        if (strMac.length() == 12 && strMac.find(':') == com::Utf8Str::npos)
        {
            char szMac[18];
            RTStrPrintf(szMac, sizeof(szMac), "%c%c:%c%c:%c%c:%c%c:%c%c:%c%c",
                        strMac[0], strMac[1], strMac[2], strMac[3], strMac[4], strMac[5],
                        strMac[6], strMac[7], strMac[8], strMac[9], strMac[10], strMac[11]);
            strMac = szMac;
        }
        com::Utf8Str strNetId = com::Utf8StrFmt("net%u", cNetDevs++);
        i_arg(pCfg, "-netdev");
        i_argFmt(pCfg, "user,id=%s", strNetId.c_str());
        i_arg(pCfg, "-device");
        i_argFmt(pCfg, "%s,netdev=%s,mac=%s", pszModel, strNetId.c_str(), strMac.c_str());
    }

    /*
     * Display: VGA + private VNC socket; no embedded display in phase 1.
     */
    i_arg(pCfg, "-vga");
    i_arg(pCfg, "std");
    i_arg(pCfg, "-display");
    i_arg(pCfg, "none");
    com::Utf8Str strDisplay;
    Global::i_getQemuExtra(pMachine, QEMU_EXTRADATA_DISPLAY, &strDisplay);
    if (!strDisplay.equalsIgnoreCase("None"))
    {
        i_arg(pCfg, "-vnc");
        i_argFmt(pCfg, "unix:%s", pCfg->strVncSocket.c_str());
    }
    else
        pCfg->strVncSocket.setNull();

    /*
     * Control and logging.
     */
    i_arg(pCfg, "-qmp");
    i_argFmt(pCfg, "unix:%s,server=on,wait=off", pCfg->strQmpSocket.c_str());
    i_arg(pCfg, "-pidfile");
    i_arg(pCfg, pCfg->strPidFile.c_str());
    i_arg(pCfg, "-D");
    i_arg(pCfg, pCfg->strLogFile.c_str());

    /*
     * Serial port 0 -> private Unix socket (useful for headless debugging).
     */
    ComPtr<ISerialPort> pSerial;
    hrc = pMachine->GetSerialPort(0, pSerial.asOutParam());
    if (SUCCEEDED(hrc) && !pSerial.isNull())
    {
        BOOL fSerialEnabled = FALSE;
        pSerial->COMGETTER(Enabled)(&fSerialEnabled);
        if (fSerialEnabled)
        {
            i_arg(pCfg, "-serial");
            i_argFmt(pCfg, "unix:%s,server=on,wait=off", pCfg->strSerialSocket.c_str());
        }
        else
            pCfg->strSerialSocket.setNull();
    }
    else
        pCfg->strSerialSocket.setNull();

    /*
     * Tolerated-but-unsupported settings: warn, do not fail the boot.
     */
    ComPtr<IAudioSettings> pAudioSettings;
    hrc = pMachine->COMGETTER(AudioSettings)(pAudioSettings.asOutParam());
    if (SUCCEEDED(hrc) && !pAudioSettings.isNull())
    {
        ComPtr<IAudioAdapter> pAudio;
        pAudioSettings->COMGETTER(Adapter)(pAudio.asOutParam());
        if (!pAudio.isNull())
        {
            BOOL fAudioEnabled = FALSE;
            pAudio->COMGETTER(Enabled)(&fAudioEnabled);
            if (fAudioEnabled)
                LogRel(("QEMU/settings: Audio is not supported by the QEMU backend yet; ignoring\n"));
        }
    }
    ComPtr<IVRDEServer> pVRDE;
    hrc = pMachine->COMGETTER(VRDEServer)(pVRDE.asOutParam());
    if (SUCCEEDED(hrc) && !pVRDE.isNull())
    {
        BOOL fVRDEEnabled = FALSE;
        pVRDE->COMGETTER(Enabled)(&fVRDEEnabled);
        if (fVRDEEnabled)
            LogRel(("QEMU/settings: VRDE is not supported by the QEMU backend; use the VNC socket instead\n"));
    }

    return VINF_SUCCESS;
}

/*static*/ int QemuSettings::i_queryVersion(const char *pszBinary, com::Utf8Str *pstrVersion, RTMSINTERVAL cTimeoutMs)
{
    AssertPtrReturn(pszBinary, VERR_INVALID_PARAMETER);
    AssertPtrReturn(pstrVersion, VERR_INVALID_POINTER);
    pstrVersion->setNull();

    const char *apszArgs[3];
    apszArgs[0] = pszBinary;
    apszArgs[1] = "-version";
    apszArgs[2] = NULL;

    RTHANDLE hStdOut;
    hStdOut.enmType = RTHANDLETYPE_PIPE;
    hStdOut.u.hPipe = NIL_RTPIPE;
    RTPIPE hRead = NIL_RTPIPE;
    int rc = RTPipeCreate(&hRead, &hStdOut.u.hPipe, RTPIPE_C_INHERIT_WRITE);
    if (RT_FAILURE(rc))
        return rc;

    RTPROCESS hProc = NIL_RTPROCESS;
    rc = RTProcCreateEx(pszBinary, apszArgs, RTENV_DEFAULT, RTPROC_FLAGS_SEARCH_PATH,
                        NULL /*phStdIn*/, &hStdOut, NULL /*phStdErr*/,
                        NULL /*pszAsUser*/, NULL /*pszPassword*/, NULL /*pvExtraData*/, &hProc);
    RTPipeClose(hStdOut.u.hPipe);
    if (RT_FAILURE(rc))
    {
        RTPipeClose(hRead);
        return rc;
    }

    char szBuf[512];
    size_t cbRead = 0;
    rc = RTPipeSelectOne(hRead, cTimeoutMs);
    if (RT_SUCCESS(rc))
        rc = RTPipeReadBlocking(hRead, szBuf, sizeof(szBuf) - 1, &cbRead);
    RTPipeClose(hRead);
    RTPROCSTATUS Status;
    if (rc == VERR_TIMEOUT)
        RTProcTerminate(hProc);
    RTProcWait(hProc, RTPROCWAIT_FLAGS_BLOCK, &Status);
    if (RT_FAILURE(rc))
        return rc;
    szBuf[cbRead] = '\0';

    /* Expected: "QEMU emulator version X.Y.Z ..." */
    const char *pszVer = RTStrStr(szBuf, "version ");
    if (!pszVer)
        return VERR_PARSE_ERROR;
    pszVer += sizeof("version ") - 1;
    char szVer[64];
    size_t cch = 0;
    while (pszVer[cch] && cch < sizeof(szVer) - 1
           && (RT_C_IS_DIGIT(pszVer[cch]) || pszVer[cch] == '.'))
    {
        szVer[cch] = pszVer[cch];
        cch++;
    }
    szVer[cch] = '\0';
    if (cch == 0)
        return VERR_PARSE_ERROR;
    *pstrVersion = szVer;
    return VINF_SUCCESS;
}
