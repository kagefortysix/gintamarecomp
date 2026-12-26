#!/usr/bin/env python3
"""Resolve missing Gintama Rumble core NIDs to their PS4 SDK function names."""
import base64
import hashlib

def nid(name: str) -> str:
    salt = bytes.fromhex("518d64a635ded8c1e6b039b1c3e55230")
    return base64.b64encode(hashlib.sha1(name.encode("ascii") + salt).digest()[:8][::-1]).decode().rstrip("=").replace("/", "-")

CANDIDATES = [
    # libSceNgs2
    "sceNgs2SystemCreate", "sceNgs2SystemCreateWithAllocator", "sceNgs2SystemDestroy",
    "sceNgs2SystemEnumHandles", "sceNgs2SystemEnumRackHandles", "sceNgs2SystemGetInfo",
    "sceNgs2SystemLock", "sceNgs2SystemUnlock", "sceNgs2SystemQueryBufferSize",
    "sceNgs2SystemRender", "sceNgs2SystemResetOption", "sceNgs2SystemSetGrainSamples",
    "sceNgs2SystemSetSampleRate", "sceNgs2RackCreate", "sceNgs2RackCreateWithAllocator",
    "sceNgs2RackDestroy", "sceNgs2RackGetInfo", "sceNgs2RackGetUserData",
    "sceNgs2RackGetVoiceHandle", "sceNgs2RackLock", "sceNgs2RackUnlock",
    "sceNgs2RackQueryBufferSize", "sceNgs2RackQueryInfo", "sceNgs2RackSetUserData",
    "sceNgs2VoiceControl", "sceNgs2VoiceGetMatrixInfo", "sceNgs2VoiceGetOwner",
    "sceNgs2VoiceGetState", "sceNgs2VoiceGetStateFlags", "sceNgs2VoiceQueryInfo",
    "sceNgs2VoiceReset", "sceNgs2CalcWaveformBlock", "sceNgs2ParseWaveformData",
    "sceNgs2ParseWaveformFile", "sceNgs2ParseWaveformUser", "sceNgs2GeomApply",
    "sceNgs2GeomCalcListener", "sceNgs2GeomResetListenerParam", "sceNgs2GeomResetSourceParam",
    "sceNgs2ReportRegisterHandler", "sceNgs2ReportUnregisterHandler",
    # libSceUlt
    "sceUltInitialize", "sceUltFinalize", "sceUltGetUlthreadRuntimeWorkAreaSize",
    "sceUltGetUlthreadWorkAreaSize", "sceUltGetWaitingQueueResourcePoolWorkAreaSize",
    "sceUltGetMutexWorkAreaSize", "sceUltGetConditionVariableWorkAreaSize",
    "sceUltGetSemaphoreWorkAreaSize", "sceUltGetQueueWorkAreaSize",
    "sceUltGetReaderWriterLockWorkAreaSize", "_sceUltUlthreadRuntimeCreate",
    "sceUltUlthreadRuntimeDestroy", "sceUltUlthreadRuntimeOptParamInitialize",
    "_sceUltUlthreadCreate", "sceUltUlthreadExit", "sceUltUlthreadJoin",
    "sceUltUlthreadTryJoin", "sceUltUlthreadYield", "sceUltUlthreadGetSelf",
    "sceUltUlthreadOptParamInitialize", "_sceUltWaitingQueueResourcePoolCreate",
    "sceUltWaitingQueueResourcePoolDestroy", "sceUltWaitingQueueResourcePoolOptParamInitialize",
    "_sceUltMutexCreate", "sceUltMutexDestroy", "sceUltMutexLock", "sceUltMutexTryLock",
    "sceUltMutexUnlock", "sceUltMutexOptParamInitialize", "_sceUltSemaphoreCreate",
    "sceUltSemaphoreDestroy", "sceUltSemaphoreAcquire", "sceUltSemaphoreTryAcquire",
    "sceUltSemaphoreRelease", "_sceUltQueueCreate", "sceUltQueueDestroy",
    "sceUltQueuePush", "sceUltQueuePop", "_sceUltConditionVariableCreate",
    "sceUltConditionVariableDestroy", "sceUltConditionVariableWait",
    "sceUltConditionVariableSignal", "sceUltConditionVariableSignalAll",
    "_sceUltInitialize", "sceUltGetUlthreadRuntimeWorkAreaSize",
    "_sceUltUlthreadRuntimeOptParamInitialize", "_sceUltUlthreadOptParamInitialize",
    "_sceUltWaitingQueueResourcePoolOptParamInitialize", "_sceUltMutexOptParamInitialize",
    # libScePlayGo
    "scePlayGoInitialize", "scePlayGoTerminate", "scePlayGoOpen", "scePlayGoClose",
    "scePlayGoGetLocus", "scePlayGoGetProgress", "scePlayGoGetToDoList",
    "scePlayGoSetToDoList", "scePlayGoGetInstallSpeed", "scePlayGoSetInstallSpeed",
    "scePlayGoGetEta", "scePlayGoGetLanguageMask", "scePlayGoSetLanguageMask",
    "scePlayGoPrefetch", "scePlayGoGetChunkId",
    # libSceSystemService
    "sceSystemServiceHideSplashScreen", "sceSystemServiceGetStatus",
    "sceSystemServiceReceiveEvent", "sceSystemServiceParamGetInt",
    "sceSystemServiceParamGetString", "sceSystemServiceGetDisplaySafeAreaInfo",
    "sceSystemServiceIsBgmPlaying", "sceSystemServiceLoadExec",
    "sceSystemServiceLaunchWebBrowser", "sceSystemServiceLaunchEventDetails",
    "sceSystemServiceReportAbnormalTermination", "sceSystemServiceGetRenderingMode",
    "sceSystemServicePowerTick", "sceSystemServiceDisableMusicPlayer",
    "sceSystemServiceReenableMusicPlayer", "sceSystemServiceSetGpuPerformance",
    "sceSystemServiceIsScreenSaverOn", "sceSystemServiceLaunchStore",
    # libSceUserService
    "sceUserServiceInitialize", "sceUserServiceTerminate",
    "sceUserServiceGetInitialUser", "sceUserServiceGetLoginUserIdList",
    "sceUserServiceGetUserName", "sceUserServiceGetEvent",
    "sceUserServiceGetUserColor", "sceUserServiceGetAppEvent",
    "sceUserServiceInitialize2", "sceUserServiceGetForegroundUser",
    # libkernel
    "sceKernelGetProcessTimeCounter", "sceKernelGetProcessTimeCounterFrequency",
    "sceKernelGetCurrentCpu", "sceKernelMapNamedFlexibleMemory",
    "sceKernelMapFlexibleMemory", "sceKernelReleaseFlexibleMemory",
    "sceKernelAvailableFlexibleMemorySize", "sceKernelConfiguredFlexibleMemorySize",
    "sceKernelAllocateMainDirectMemory", "sceKernelCheckedReleaseDirectMemory",
    "sceKernelAvailableDirectMemorySize", "sceKernelCreateEventFlag",
    "sceKernelDeleteEventFlag", "sceKernelSetEventFlag", "sceKernelClearEventFlag",
    "sceKernelWaitEventFlag", "sceKernelPollEventFlag", "sceKernelCancelEventFlag",
    "sceKernelGetModuleInfo", "sceKernelGetModuleList", "sceKernelLoadStartModule",
    "sceKernelStopUnloadModule", "sceKernelDlsym", "sceKernelStat", "sceKernelFstat",
    "sceKernelChmod", "sceKernelMkdir", "sceKernelRmdir", "sceKernelUnlink",
    "sceKernelRename", "sceKernelPread", "sceKernelPwrite", "sceKernelReadv",
    "sceKernelWritev", "sceKernelUsleep", "sceKernelNanosleep", "sceKernelSleep",
    "sceKernelClockGettime", "sceKernelGettimeofday", "sceKernelIsNeoMode",
    "sceKernelSetVirtualRangeName", "sceKernelBatchMap", "sceKernelBatchMap2",
    "sceKernelMprotect", "sceKernelMunmap", "sceKernelMmap", "sceKernelGetCpumode",
    "sceKernelGetCpumodeGame", "sceKernelGetdents", "sceKernelFsync",
    "sceKernelTruncate", "sceKernelFtruncate", "sceKernelGetCpuFrequency",
    "scePthreadEqual", "scePthreadGetname", "scePthreadSetname", "scePthreadCancel",
    "scePthreadOnce", "scePthreadKeyCreate", "scePthreadKeyDelete",
    "scePthreadSetspecific", "scePthreadGetspecific", "scePthreadAttrGet",
    "scePthreadAttrGetaffinity", "scePthreadAttrGetdetachstate",
    "scePthreadAttrGetguardsize", "scePthreadAttrGetinheritsched",
    "scePthreadAttrGetschedparam", "scePthreadAttrGetschedpolicy",
    "scePthreadAttrGetstack", "scePthreadAttrGetstackaddr",
    "scePthreadAttrGetstacksize", "scePthreadAttrSetguardsize",
    "scePthreadAttrSetstack", "scePthreadAttrSetstackaddr",
    "sceKernelAddReadEvent", "sceKernelAddWriteEvent", "sceKernelAddTimerEvent",
    "sceKernelAddUserEvent", "sceKernelAddUserEventEdge", "sceKernelTriggerUserEvent",
    "sceKernelDeleteUserEvent", "sceKernelGetEventData", "sceKernelGetEventFflags",
    "sceKernelGetEventFilter", "sceKernelGetEventId", "sceKernelGetEventUserData",
    "sceKernelGetEventError", "sceKernelDebugOutText", "sceKernelGetCompiledSdkVersion",
    "sceKernelGetFsSandboxRandomWord", "sceKernelReserveVirtualRange",
    "sceKernelMapNamedDirectMemory", "sceKernelMtypeprotect",
    "sceKernelGetProcessTime", "sceKernelReadTsc", "sceKernelGetTscFrequency",
    "sceKernelCreateSema", "sceKernelDeleteSema", "sceKernelWaitSema",
    "sceKernelPollSema", "sceKernelSignalSema", "sceKernelCancelSema",
    "sceKernelOpen", "sceKernelClose", "sceKernelRead", "sceKernelWrite",
    "sceKernelLseek", "sceKernelCheckReachability",
]

TARGETS = {
    "libSceNgs2": [
        "hyVLT2VlOYk", "cLV4aiT9JpA", "lCqD7oycmIM", "MwmHz8pAdAo", "0eFLVCfWVds",
        "koBbCMvOKWw", "u-WrYDaJA3k", "pgFAiLR5qT4", "i0VnXM-C9fc", "uu94irFOGpA",
    ],
    "libScePlayGo": ["Uco1I0dlDi8", "MPe0EeBGM-E"],
    "libSceSystemService": ["x1UB9bwDSOw", "1n37q1Bvc5Y", "9kPCz7Or+1Y"],
    "libSceUlt": [
        "znI3q8S7KQ4", "vIuen2qlRmo", "jw9FkZBXo-g", "hZIg1EWGsHM",
        "gCeAI57LGgI", "-gxcs521SvA", "grs2pbc2awM", "HFd-lpjGxJA",
    ],
    "libSceUserService": ["lUoqwTQu4Go"],
    "libkernel": [
        "WslcK1FQcGI", "PZku4ZrXJqg", "7uhBFWRAS60", "BpFoboUJoZU",
        "8mql9OcQnd4", "IOnSvHzqu6A", "JTvBflhYazQ", "Bvn74vj6oLo", "How7B8Oet6k",
    ],
}

nmap = {nid(c): c for c in CANDIDATES}
for mod, nids in TARGETS.items():
    print(f"[{mod}]")
    for t in nids:
        print(f"  {t} -> {nmap.get(t, '?')}")
