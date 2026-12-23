/*
 * BRoicesDriver.c
 *
 * AudioServerPlugIn HAL driver for BRoices.
 *
 * Exposes a single virtual audio input device named "BRoices" (2 channels,
 * 48 kHz, 32-bit float interleaved).  Audio is read from a POSIX shared memory
 * ring buffer that is created and filled by the BRoices application
 * (com.brahard.BRoices.shm).  If the app is not running or has not produced
 * audio yet, the input stream simply delivers silence.
 *
 * Modeled closely on Apple's NullAudio sample driver.
 */

#include <CoreAudio/AudioHardware.h>
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#include "BRoicesShared.h"

/* ------------------------------------------------------------------ ids */

enum {
    kObjectID_PlugIn     = kAudioObjectPlugInObject,
    kObjectID_Box        = 2,
    kObjectID_Device     = 3,
    kObjectID_Stream_Input = 4
};

#define kBox_UID            "com.brahard.BRoices.Box"
#define kDevice_UID         "com.brahard.BRoices.Device"
#define kDevice_ModelUID    "com.brahard.BRoices.DeviceModel"
#define kBox_Name           "BRoices"
#define kDevice_Name        "BRoices"
#define kManufacturer       "BRhar"
#define kPlugIn_BundleID    "com.brahard.BRoicesDriver"

#define kDevice_RingBufferSize 16384

/* ----------------------------------------------------------------- state */

static pthread_mutex_t          gPlugIn_StateMutex = PTHREAD_MUTEX_INITIALIZER;
static UInt32                   gPlugIn_RefCount = 1;
static AudioServerPlugInHostRef gPlugIn_Host = NULL;

static CFStringRef              gBox_Name = NULL;      /* "BRoices" */
static CFStringRef              gDevice_Name = NULL;   /* "BRoices" */
static Boolean                  gBox_Acquired = true;

static pthread_mutex_t          gDevice_IOMutex = PTHREAD_MUTEX_INITIALIZER;
static Float64                  gDevice_SampleRate = BROICES_SAMPLE_RATE;
static UInt64                   gDevice_IOIsRunning = 0;
static Float64                  gDevice_HostTicksPerFrame = 0.0;
static UInt64                   gDevice_NumberTimeStamps = 0;
static Float64                  gDevice_AnchorSampleTime = 0.0;
static UInt64                   gDevice_AnchorHostTime = 0;
static bool                     gStream_Input_IsActive = true;

/* Shared memory consumer state (used from the IO thread). */
static void*                    gShmBase = NULL;
static BRoicesShmHeader*        gShmHeader = NULL;
static float*                   gShmRing = NULL;
static int                      gShmFd = -1;
static uint64_t                 gShmReadSeq = 0;
static bool                     gShmReadInitialized = false;
static uint64_t                 gShmLastWriteSeq = 0;

/* Forward declarations. */
void* BRoices_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID);

static HRESULT  BRoices_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface);
static ULONG    BRoices_AddRef(void* inDriver);
static ULONG    BRoices_Release(void* inDriver);
static OSStatus BRoices_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost);
static OSStatus BRoices_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID);
static OSStatus BRoices_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID);
static OSStatus BRoices_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus BRoices_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus BRoices_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static OSStatus BRoices_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static Boolean  BRoices_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress);
static OSStatus BRoices_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable);
static OSStatus BRoices_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize);
static OSStatus BRoices_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData);
static OSStatus BRoices_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData);
static OSStatus BRoices_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus BRoices_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus BRoices_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed);
static OSStatus BRoices_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace);
static OSStatus BRoices_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);
static OSStatus BRoices_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer);
static OSStatus BRoices_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);

static Boolean  BRoices_HasPlugInProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress);
static OSStatus BRoices_IsPlugInPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable);
static OSStatus BRoices_GetPlugInPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize);
static OSStatus BRoices_GetPlugInPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData);
static OSStatus BRoices_SetPlugInPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData, UInt32* outNumberPropertiesChanged, AudioObjectPropertyAddress outChangedAddresses[2]);

static Boolean  BRoices_HasBoxProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress);
static OSStatus BRoices_IsBoxPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable);
static OSStatus BRoices_GetBoxPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize);
static OSStatus BRoices_GetBoxPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData);
static OSStatus BRoices_SetBoxPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData, UInt32* outNumberPropertiesChanged, AudioObjectPropertyAddress outChangedAddresses[2]);

static Boolean  BRoices_HasDeviceProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress);
static OSStatus BRoices_IsDevicePropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable);
static OSStatus BRoices_GetDevicePropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize);
static OSStatus BRoices_GetDevicePropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData);
static OSStatus BRoices_SetDevicePropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData, UInt32* outNumberPropertiesChanged, AudioObjectPropertyAddress outChangedAddresses[2]);

static Boolean  BRoices_HasStreamProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress);
static OSStatus BRoices_IsStreamPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable);
static OSStatus BRoices_GetStreamPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize);
static OSStatus BRoices_GetStreamPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData);
static OSStatus BRoices_SetStreamPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData, UInt32* outNumberPropertiesChanged, AudioObjectPropertyAddress outChangedAddresses[2]);

/* ----------------------------------------------------------- the interface */

static AudioServerPlugInDriverInterface gAudioServerPlugInDriverInterface =
{
    NULL,
    BRoices_QueryInterface,
    BRoices_AddRef,
    BRoices_Release,
    BRoices_Initialize,
    BRoices_CreateDevice,
    BRoices_DestroyDevice,
    BRoices_AddDeviceClient,
    BRoices_RemoveDeviceClient,
    BRoices_PerformDeviceConfigurationChange,
    BRoices_AbortDeviceConfigurationChange,
    BRoices_HasProperty,
    BRoices_IsPropertySettable,
    BRoices_GetPropertyDataSize,
    BRoices_GetPropertyData,
    BRoices_SetPropertyData,
    BRoices_StartIO,
    BRoices_StopIO,
    BRoices_GetZeroTimeStamp,
    BRoices_WillDoIOOperation,
    BRoices_BeginIOOperation,
    BRoices_DoIOOperation,
    BRoices_EndIOOperation
};

static AudioServerPlugInDriverInterface* gAudioServerPlugInDriverInterfacePtr = &gAudioServerPlugInDriverInterface;
static AudioServerPlugInDriverRef gAudioServerPlugInDriverRef = &gAudioServerPlugInDriverInterfacePtr;

/* ------------------------------------------------------------------ factory */

void* BRoices_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID)
{
    (void)inAllocator;
    if (inRequestedTypeUUID != NULL && CFEqual(inRequestedTypeUUID, kAudioServerPlugInTypeUUID)) {
        return gAudioServerPlugInDriverRef;
    }
    return NULL;
}

/* ---------------------------------------------------------------- IUnknown */

static HRESULT BRoices_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface)
{
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (outInterface == NULL) return kAudioHardwareIllegalOperationError;
    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
    if (requested == NULL) return kAudioHardwareIllegalOperationError;
    HRESULT result = E_NOINTERFACE;
    if (CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID)) {
        pthread_mutex_lock(&gPlugIn_StateMutex);
        ++gPlugIn_RefCount;
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        *outInterface = gAudioServerPlugInDriverRef;
        result = 0;
    }
    CFRelease(requested);
    return result;
}

static ULONG BRoices_AddRef(void* inDriver)
{
    if (inDriver != gAudioServerPlugInDriverRef) return 0;
    pthread_mutex_lock(&gPlugIn_StateMutex);
    if (gPlugIn_RefCount < UINT32_MAX) ++gPlugIn_RefCount;
    ULONG result = gPlugIn_RefCount;
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    return result;
}

static ULONG BRoices_Release(void* inDriver)
{
    if (inDriver != gAudioServerPlugInDriverRef) return 0;
    pthread_mutex_lock(&gPlugIn_StateMutex);
    if (gPlugIn_RefCount > 0) --gPlugIn_RefCount;
    ULONG result = gPlugIn_RefCount;
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    return result;
}

/* --------------------------------------------------------------- lifecycle */

static OSStatus BRoices_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost)
{
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    gPlugIn_Host = inHost;
    if (gBox_Name == NULL) gBox_Name = CFSTR(kBox_Name);
    if (gDevice_Name == NULL) gDevice_Name = CFSTR(kDevice_Name);

    struct mach_timebase_info timebase;
    mach_timebase_info(&timebase);
    Float64 hostClockFrequency = (Float64)timebase.denom / (Float64)timebase.numer;
    hostClockFrequency *= 1000000000.0;
    gDevice_HostTicksPerFrame = hostClockFrequency / gDevice_SampleRate;

    /* Opening the shared memory is deferred until IO so that stale segments
       from a previous app run are not held during driver startup. */
    return noErr;
}

static OSStatus BRoices_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID)
{
    (void)inDescription; (void)inClientInfo; (void)outDeviceObjectID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus BRoices_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID)
{
    (void)inDeviceObjectID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus BRoices_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo)
{
    (void)inDeviceObjectID; (void)inClientInfo;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    return noErr;
}

static OSStatus BRoices_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo)
{
    (void)inDeviceObjectID; (void)inClientInfo;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    return noErr;
}

static OSStatus BRoices_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo)
{
    (void)inChangeAction; (void)inChangeInfo;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    return noErr;
}

static OSStatus BRoices_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo)
{
    (void)inChangeAction; (void)inChangeInfo;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    return noErr;
}

/* -------------------------------------------------------------- properties */

static Boolean BRoices_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress)
{
    switch (inObjectID) {
        case kObjectID_PlugIn:
            return BRoices_HasPlugInProperty(inDriver, inObjectID, inClientProcessID, inAddress);
        case kObjectID_Box:
            return BRoices_HasBoxProperty(inDriver, inObjectID, inClientProcessID, inAddress);
        case kObjectID_Device:
            return BRoices_HasDeviceProperty(inDriver, inObjectID, inClientProcessID, inAddress);
        case kObjectID_Stream_Input:
            return BRoices_HasStreamProperty(inDriver, inObjectID, inClientProcessID, inAddress);
        default:
            return false;
    }
}

static OSStatus BRoices_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable)
{
    switch (inObjectID) {
        case kObjectID_PlugIn:
            return BRoices_IsPlugInPropertySettable(inDriver, inObjectID, inClientProcessID, inAddress, outIsSettable);
        case kObjectID_Box:
            return BRoices_IsBoxPropertySettable(inDriver, inObjectID, inClientProcessID, inAddress, outIsSettable);
        case kObjectID_Device:
            return BRoices_IsDevicePropertySettable(inDriver, inObjectID, inClientProcessID, inAddress, outIsSettable);
        case kObjectID_Stream_Input:
            return BRoices_IsStreamPropertySettable(inDriver, inObjectID, inClientProcessID, inAddress, outIsSettable);
        default:
            return kAudioHardwareBadObjectError;
    }
}

static OSStatus BRoices_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize)
{
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    switch (inObjectID) {
        case kObjectID_PlugIn:
            return BRoices_GetPlugInPropertyDataSize(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, outDataSize);
        case kObjectID_Box:
            return BRoices_GetBoxPropertyDataSize(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, outDataSize);
        case kObjectID_Device:
            return BRoices_GetDevicePropertyDataSize(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, outDataSize);
        case kObjectID_Stream_Input:
            return BRoices_GetStreamPropertyDataSize(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, outDataSize);
        default:
            return kAudioHardwareBadObjectError;
    }
}

static OSStatus BRoices_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData)
{
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    if (outData == NULL) return kAudioHardwareIllegalOperationError;
    switch (inObjectID) {
        case kObjectID_PlugIn:
            return BRoices_GetPlugInPropertyData(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, inDataSize, outDataSize, outData);
        case kObjectID_Box:
            return BRoices_GetBoxPropertyData(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, inDataSize, outDataSize, outData);
        case kObjectID_Device:
            return BRoices_GetDevicePropertyData(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, inDataSize, outDataSize, outData);
        case kObjectID_Stream_Input:
            return BRoices_GetStreamPropertyData(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, inDataSize, outDataSize, outData);
        default:
            return kAudioHardwareBadObjectError;
    }
}

static OSStatus BRoices_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData)
{
    UInt32 changed = 0;
    AudioObjectPropertyAddress changedAddresses[2];
    OSStatus result = kAudioHardwareBadObjectError;
    switch (inObjectID) {
        case kObjectID_PlugIn:
            result = BRoices_SetPlugInPropertyData(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, inDataSize, inData, &changed, changedAddresses);
            break;
        case kObjectID_Box:
            result = BRoices_SetBoxPropertyData(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, inDataSize, inData, &changed, changedAddresses);
            break;
        case kObjectID_Device:
            result = BRoices_SetDevicePropertyData(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, inDataSize, inData, &changed, changedAddresses);
            break;
        case kObjectID_Stream_Input:
            result = BRoices_SetStreamPropertyData(inDriver, inObjectID, inClientProcessID, inAddress, inQualifierDataSize, inQualifierData, inDataSize, inData, &changed, changedAddresses);
            break;
        default:
            break;
    }
    if (changed > 0 && gPlugIn_Host != NULL) {
        gPlugIn_Host->PropertiesChanged(gPlugIn_Host, inObjectID, changed, changedAddresses);
    }
    return result;
}

/* ------------------------------------------------------------- plug-in props */

static Boolean BRoices_HasPlugInProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress)
{
    (void)inClientProcessID;
    if (inDriver != gAudioServerPlugInDriverRef) return false;
    if (inAddress == NULL) return false;
    if (inObjectID != kObjectID_PlugIn) return false;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyBoxList:
        case kAudioPlugInPropertyTranslateUIDToBox:
        case kAudioPlugInPropertyDeviceList:
        case kAudioPlugInPropertyTranslateUIDToDevice:
        case kAudioPlugInPropertyResourceBundle:
            return true;
        default:
            return false;
    }
}

static OSStatus BRoices_IsPlugInPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable)
{
    (void)inClientProcessID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outIsSettable == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_PlugIn) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyBoxList:
        case kAudioPlugInPropertyTranslateUIDToBox:
        case kAudioPlugInPropertyDeviceList:
        case kAudioPlugInPropertyTranslateUIDToDevice:
        case kAudioPlugInPropertyResourceBundle:
            *outIsSettable = false;
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_GetPlugInPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize)
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_PlugIn) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioObjectPropertyManufacturer:
        case kAudioPlugInPropertyResourceBundle:
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 2 * sizeof(AudioObjectID);
            return noErr;
        case kAudioPlugInPropertyBoxList:
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioPlugInPropertyTranslateUIDToBox:
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioPlugInPropertyDeviceList:
            *outDataSize = gBox_Acquired ? sizeof(AudioObjectID) : 0;
            return noErr;
        case kAudioPlugInPropertyTranslateUIDToDevice:
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_GetPlugInPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData)
{
    (void)inClientProcessID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    if (outData == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_PlugIn) return kAudioHardwareBadObjectError;
    UInt32 items = 0;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *((AudioClassID*)outData) = kAudioObjectClassID;
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *((AudioClassID*)outData) = kAudioPlugInClassID;
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyOwner:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *((AudioObjectID*)outData) = kAudioObjectUnknown;
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioObjectPropertyManufacturer:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR(kManufacturer);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyOwnedObjects:
            items = inDataSize / sizeof(AudioObjectID);
            if (items > 2) items = 2;
            if (items > 1) ((AudioObjectID*)outData)[0] = kObjectID_Box;
            if (items > 1) ((AudioObjectID*)outData)[1] = kObjectID_Device;
            else if (items > 0) ((AudioObjectID*)outData)[0] = kObjectID_Box;
            *outDataSize = items * sizeof(AudioObjectID);
            return noErr;
        case kAudioPlugInPropertyBoxList:
            items = inDataSize / sizeof(AudioObjectID);
            if (items > 1) items = 1;
            if (items > 0) ((AudioObjectID*)outData)[0] = kObjectID_Box;
            *outDataSize = items * sizeof(AudioObjectID);
            return noErr;
        case kAudioPlugInPropertyTranslateUIDToBox:
            if (inQualifierDataSize != sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            if (inQualifierData == NULL) return kAudioHardwareBadPropertySizeError;
            if (CFStringCompare(*((CFStringRef*)inQualifierData), CFSTR(kBox_UID), 0) == kCFCompareEqualTo)
                *((AudioObjectID*)outData) = kObjectID_Box;
            else
                *((AudioObjectID*)outData) = kAudioObjectUnknown;
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioPlugInPropertyDeviceList:
            items = inDataSize / sizeof(AudioObjectID);
            if (items > (gBox_Acquired ? 1u : 0u)) items = gBox_Acquired ? 1u : 0u;
            if (items > 0) ((AudioObjectID*)outData)[0] = kObjectID_Device;
            *outDataSize = items * sizeof(AudioObjectID);
            return noErr;
        case kAudioPlugInPropertyTranslateUIDToDevice:
            if (inQualifierDataSize != sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            if (inQualifierData == NULL) return kAudioHardwareBadPropertySizeError;
            if (CFStringCompare(*((CFStringRef*)inQualifierData), CFSTR(kDevice_UID), 0) == kCFCompareEqualTo)
                *((AudioObjectID*)outData) = kObjectID_Device;
            else
                *((AudioObjectID*)outData) = kAudioObjectUnknown;
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioPlugInPropertyResourceBundle:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR("");
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_SetPlugInPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData, UInt32* outNumberPropertiesChanged, AudioObjectPropertyAddress outChangedAddresses[2])
{
    (void)inObjectID; (void)inClientProcessID; (void)inAddress; (void)inQualifierDataSize;
    (void)inQualifierData; (void)inDataSize; (void)inData; (void)outChangedAddresses;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (outNumberPropertiesChanged == NULL) return kAudioHardwareIllegalOperationError;
    *outNumberPropertiesChanged = 0;
    return kAudioHardwareUnknownPropertyError;
}

/* ----------------------------------------------------------------- box props */

static Boolean BRoices_HasBoxProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress)
{
    (void)inClientProcessID;
    if (inDriver != gAudioServerPlugInDriverRef) return false;
    if (inAddress == NULL) return false;
    if (inObjectID != kObjectID_Box) return false;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyModelName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioObjectPropertyIdentify:
        case kAudioObjectPropertySerialNumber:
        case kAudioObjectPropertyFirmwareVersion:
        case kAudioBoxPropertyBoxUID:
        case kAudioBoxPropertyTransportType:
        case kAudioBoxPropertyHasAudio:
        case kAudioBoxPropertyHasVideo:
        case kAudioBoxPropertyHasMIDI:
        case kAudioBoxPropertyIsProtected:
        case kAudioBoxPropertyAcquired:
        case kAudioBoxPropertyAcquisitionFailed:
        case kAudioBoxPropertyDeviceList:
            return true;
        default:
            return false;
    }
}

static OSStatus BRoices_IsBoxPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable)
{
    (void)inClientProcessID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outIsSettable == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Box) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyModelName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioObjectPropertySerialNumber:
        case kAudioObjectPropertyFirmwareVersion:
        case kAudioBoxPropertyBoxUID:
        case kAudioBoxPropertyTransportType:
        case kAudioBoxPropertyHasAudio:
        case kAudioBoxPropertyHasVideo:
        case kAudioBoxPropertyHasMIDI:
        case kAudioBoxPropertyIsProtected:
        case kAudioBoxPropertyAcquisitionFailed:
        case kAudioBoxPropertyDeviceList:
            *outIsSettable = false;
            return noErr;
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyIdentify:
        case kAudioBoxPropertyAcquired:
            *outIsSettable = true;
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_GetBoxPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize)
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Box) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyModelName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertySerialNumber:
        case kAudioObjectPropertyFirmwareVersion:
        case kAudioBoxPropertyBoxUID:
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return noErr;
        case kAudioObjectPropertyIdentify:
        case kAudioBoxPropertyTransportType:
        case kAudioBoxPropertyHasAudio:
        case kAudioBoxPropertyHasVideo:
        case kAudioBoxPropertyHasMIDI:
        case kAudioBoxPropertyIsProtected:
        case kAudioBoxPropertyAcquired:
        case kAudioBoxPropertyAcquisitionFailed:
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioBoxPropertyDeviceList:
            pthread_mutex_lock(&gPlugIn_StateMutex);
            *outDataSize = gBox_Acquired ? sizeof(AudioObjectID) : 0;
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_GetBoxPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData)
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    if (outData == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Box) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *((AudioClassID*)outData) = kAudioObjectClassID;
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *((AudioClassID*)outData) = kAudioBoxClassID;
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyOwner:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *((AudioObjectID*)outData) = kObjectID_PlugIn;
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioObjectPropertyName:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = gBox_Name ? gBox_Name : CFSTR(kBox_Name);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyModelName:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR("BRoices Virtual Audio");
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyManufacturer:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR(kManufacturer);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return noErr;
        case kAudioObjectPropertyIdentify:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioObjectPropertySerialNumber:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR("BRoices-0001");
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyFirmwareVersion:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR("1.2");
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioBoxPropertyBoxUID:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR(kBox_UID);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioBoxPropertyTransportType:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = kAudioDeviceTransportTypeVirtual;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioBoxPropertyHasAudio:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 1;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioBoxPropertyHasVideo:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioBoxPropertyHasMIDI:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioBoxPropertyIsProtected:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioBoxPropertyAcquired:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = gBox_Acquired ? 1 : 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioBoxPropertyAcquisitionFailed:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioBoxPropertyDeviceList: {
            UInt32 items = inDataSize / sizeof(AudioObjectID);
            pthread_mutex_lock(&gPlugIn_StateMutex);
            if (!gBox_Acquired) items = 0;
            else if (items > 1) items = 1;
            if (items > 0) ((AudioObjectID*)outData)[0] = kObjectID_Device;
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            *outDataSize = items * sizeof(AudioObjectID);
            return noErr;
        }
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_SetBoxPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData, UInt32* outNumberPropertiesChanged, AudioObjectPropertyAddress outChangedAddresses[2])
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    (void)inDataSize; (void)inData;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outNumberPropertiesChanged == NULL) return kAudioHardwareIllegalOperationError;
    if (outChangedAddresses == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Box) return kAudioHardwareBadObjectError;
    *outNumberPropertiesChanged = 0;
    switch (inAddress->mSelector) {
        case kAudioBoxPropertyAcquired:
            /* Box is always acquired; accept and report no change. */
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

/* -------------------------------------------------------------- device props */

static Boolean BRoices_HasDeviceProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress)
{
    (void)inClientProcessID;
    if (inDriver != gAudioServerPlugInDriverRef) return false;
    if (inAddress == NULL) return false;
    if (inObjectID != kObjectID_Device) return false;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyRelatedDevices:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceIsRunningSomewhere:
        case kAudioObjectPropertyControlList:
        case kAudioDevicePropertyNominalSampleRate:
        case kAudioDevicePropertyAvailableNominalSampleRates:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyZeroTimeStampPeriod:
        case kAudioDevicePropertyStreams:
            return true;
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyPreferredChannelsForStereo:
        case kAudioDevicePropertyPreferredChannelLayout:
            return (inAddress->mScope == kAudioObjectPropertyScopeInput) ||
                   (inAddress->mScope == kAudioObjectPropertyScopeOutput);
        default:
            return false;
    }
}

static OSStatus BRoices_IsDevicePropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable)
{
    (void)inClientProcessID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outIsSettable == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyRelatedDevices:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceIsRunningSomewhere:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyAvailableNominalSampleRates:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyPreferredChannelsForStereo:
        case kAudioDevicePropertyPreferredChannelLayout:
        case kAudioDevicePropertyZeroTimeStampPeriod:
            *outIsSettable = false;
            return noErr;
        case kAudioDevicePropertyNominalSampleRate:
            *outIsSettable = false;
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_GetDevicePropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize)
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyOwnedObjects:
            switch (inAddress->mScope) {
                case kAudioObjectPropertyScopeGlobal:
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                case kAudioObjectPropertyScopeInput:
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                default:
                    *outDataSize = 0;
                    break;
            }
            return noErr;
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceIsRunningSomewhere:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioObjectPropertyControlList:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyPreferredChannelsForStereo:
        case kAudioDevicePropertyZeroTimeStampPeriod:
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioDevicePropertyStreams:
            *outDataSize = (inAddress->mScope == kAudioObjectPropertyScopeOutput) ? 0 : sizeof(AudioObjectID);
            return noErr;
        case kAudioDevicePropertyNominalSampleRate:
            *outDataSize = sizeof(Float64);
            return noErr;
        case kAudioDevicePropertyAvailableNominalSampleRates:
            *outDataSize = sizeof(AudioValueRange);
            return noErr;
        case kAudioDevicePropertyPreferredChannelLayout:
            *outDataSize = offsetof(AudioChannelLayout, mChannelDescriptions) + 2 * sizeof(AudioChannelDescription);
            return noErr;
        case kAudioDevicePropertyRelatedDevices:
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_GetDevicePropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData)
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    if (outData == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *((AudioClassID*)outData) = kAudioObjectClassID;
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *((AudioClassID*)outData) = kAudioDeviceClassID;
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyOwner:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *((AudioObjectID*)outData) = kObjectID_PlugIn;
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioObjectPropertyName:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = gDevice_Name ? gDevice_Name : CFSTR(kDevice_Name);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyManufacturer:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR(kManufacturer);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioObjectPropertyOwnedObjects: {
            UInt32 items = inDataSize / sizeof(AudioObjectID);
            if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                if (items > 1) items = 1;
                if (items > 0) ((AudioObjectID*)outData)[0] = kObjectID_Stream_Input;
                *outDataSize = items * sizeof(AudioObjectID);
            } else if (inAddress->mScope == kAudioObjectPropertyScopeGlobal) {
                if (items > 1) items = 1;
                if (items > 0) ((AudioObjectID*)outData)[0] = kObjectID_Stream_Input;
                *outDataSize = items * sizeof(AudioObjectID);
            } else {
                *outDataSize = 0;
            }
            return noErr;
        }
        case kAudioDevicePropertyDeviceUID:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR(kDevice_UID);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioDevicePropertyModelUID:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *((CFStringRef*)outData) = CFSTR(kDevice_ModelUID);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        case kAudioDevicePropertyTransportType:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = kAudioDeviceTransportTypeVirtual;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioDevicePropertyRelatedDevices:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *((AudioObjectID*)outData) = kObjectID_Device;
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioDevicePropertyClockDomain:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioDevicePropertyDeviceIsAlive:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 1;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceIsRunningSomewhere: {
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            pthread_mutex_lock(&gPlugIn_StateMutex);
            *((UInt32*)outData) = (gDevice_IOIsRunning > 0) ? 1 : 0;
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            *outDataSize = sizeof(UInt32);
            return noErr;
        }
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = (inAddress->mScope == kAudioObjectPropertyScopeInput) ? 1 : 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioDevicePropertyLatency:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioDevicePropertySafetyOffset:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioDevicePropertyStreams: {
            UInt32 items = inDataSize / sizeof(AudioObjectID);
            if (inAddress->mScope == kAudioObjectPropertyScopeOutput) {
                *outDataSize = 0;
                return noErr;
            }
            if (items > 1) items = 1;
            if (items > 0) ((AudioObjectID*)outData)[0] = kObjectID_Stream_Input;
            *outDataSize = items * sizeof(AudioObjectID);
            return noErr;
        }
        case kAudioObjectPropertyControlList:
            *outDataSize = 0;
            return noErr;
        case kAudioDevicePropertyNominalSampleRate:
            if (inDataSize < sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
            *((Float64*)outData) = gDevice_SampleRate;
            *outDataSize = sizeof(Float64);
            return noErr;
        case kAudioDevicePropertyAvailableNominalSampleRates:
            if (inDataSize < sizeof(AudioValueRange)) return kAudioHardwareBadPropertySizeError;
            ((AudioValueRange*)outData)[0].mMinimum = BROICES_SAMPLE_RATE;
            ((AudioValueRange*)outData)[0].mMaximum = BROICES_SAMPLE_RATE;
            *outDataSize = sizeof(AudioValueRange);
            return noErr;
        case kAudioDevicePropertyIsHidden:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioDevicePropertyPreferredChannelsForStereo:
            if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            ((UInt32*)outData)[0] = 1;
            ((UInt32*)outData)[1] = 2;
            *outDataSize = 2 * sizeof(UInt32);
            return noErr;
        case kAudioDevicePropertyPreferredChannelLayout: {
            const UInt32 aclSize = offsetof(AudioChannelLayout, mChannelDescriptions) + 2 * sizeof(AudioChannelDescription);
            if (inDataSize < aclSize) return kAudioHardwareBadPropertySizeError;
            memset(outData, 0, aclSize);
            AudioChannelLayout* layout = (AudioChannelLayout*)outData;
            layout->mChannelLayoutTag = kAudioChannelLayoutTag_Stereo;
            layout->mChannelBitmap = 0;
            layout->mNumberChannelDescriptions = 2;
            layout->mChannelDescriptions[0].mChannelLabel = kAudioChannelLabel_Left;
            layout->mChannelDescriptions[1].mChannelLabel = kAudioChannelLabel_Right;
            *outDataSize = aclSize;
            return noErr;
        }
        case kAudioDevicePropertyZeroTimeStampPeriod:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = kDevice_RingBufferSize;
            *outDataSize = sizeof(UInt32);
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_SetDevicePropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData, UInt32* outNumberPropertiesChanged, AudioObjectPropertyAddress outChangedAddresses[2])
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    (void)inDataSize; (void)inData; (void)outChangedAddresses;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outNumberPropertiesChanged == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    *outNumberPropertiesChanged = 0;
    return kAudioHardwareUnknownPropertyError;
}

/* -------------------------------------------------------------- stream props */

static Boolean BRoices_HasStreamProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress)
{
    (void)inClientProcessID;
    if (inDriver != gAudioServerPlugInDriverRef) return false;
    if (inAddress == NULL) return false;
    if (inObjectID != kObjectID_Stream_Input) return false;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            return true;
        default:
            return false;
    }
}

static OSStatus BRoices_IsStreamPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable)
{
    (void)inClientProcessID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outIsSettable == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Stream_Input) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            *outIsSettable = false;
            return noErr;
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            *outIsSettable = true;
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_GetStreamPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize)
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Stream_Input) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return noErr;
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            *outDataSize = sizeof(AudioStreamBasicDescription);
            return noErr;
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            *outDataSize = sizeof(AudioStreamRangedDescription);
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_GetStreamPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData)
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outDataSize == NULL) return kAudioHardwareIllegalOperationError;
    if (outData == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Stream_Input) return kAudioHardwareBadObjectError;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *((AudioClassID*)outData) = kAudioObjectClassID;
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *((AudioClassID*)outData) = kAudioStreamClassID;
            *outDataSize = sizeof(AudioClassID);
            return noErr;
        case kAudioObjectPropertyOwner:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *((AudioObjectID*)outData) = kObjectID_Device;
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return noErr;
        case kAudioStreamPropertyIsActive:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = gStream_Input_IsActive ? 1 : 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioStreamPropertyDirection:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 1;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioStreamPropertyTerminalType:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = kAudioStreamTerminalTypeMicrophone;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioStreamPropertyStartingChannel:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 1;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioStreamPropertyLatency:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *((UInt32*)outData) = 0;
            *outDataSize = sizeof(UInt32);
            return noErr;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: {
            if (inDataSize < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
            AudioStreamBasicDescription* format = (AudioStreamBasicDescription*)outData;
            memset(format, 0, sizeof(*format));
            format->mSampleRate = gDevice_SampleRate;
            format->mFormatID = kAudioFormatLinearPCM;
            format->mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
            format->mBytesPerPacket = 8;
            format->mFramesPerPacket = 1;
            format->mBytesPerFrame = 8;
            format->mChannelsPerFrame = 2;
            format->mBitsPerChannel = 32;
            *outDataSize = sizeof(AudioStreamBasicDescription);
            return noErr;
        }
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            UInt32 items = inDataSize / sizeof(AudioStreamRangedDescription);
            if (items > 1) items = 1;
            if (items > 0) {
                AudioStreamRangedDescription* range = (AudioStreamRangedDescription*)outData;
                memset(range, 0, sizeof(*range));
                range->mFormat.mSampleRate = gDevice_SampleRate;
                range->mFormat.mFormatID = kAudioFormatLinearPCM;
                range->mFormat.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
                range->mFormat.mBytesPerPacket = 8;
                range->mFormat.mFramesPerPacket = 1;
                range->mFormat.mBytesPerFrame = 8;
                range->mFormat.mChannelsPerFrame = 2;
                range->mFormat.mBitsPerChannel = 32;
                range->mSampleRateRange.mMinimum = gDevice_SampleRate;
                range->mSampleRateRange.mMaximum = gDevice_SampleRate;
            }
            *outDataSize = items * sizeof(AudioStreamRangedDescription);
            return noErr;
        }
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus BRoices_SetStreamPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData, UInt32* outNumberPropertiesChanged, AudioObjectPropertyAddress outChangedAddresses[2])
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    (void)inData; (void)outChangedAddresses;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inAddress == NULL) return kAudioHardwareIllegalOperationError;
    if (outNumberPropertiesChanged == NULL) return kAudioHardwareIllegalOperationError;
    if (inObjectID != kObjectID_Stream_Input) return kAudioHardwareBadObjectError;
    *outNumberPropertiesChanged = 0;
    switch (inAddress->mSelector) {
        case kAudioStreamPropertyIsActive:
            if (inDataSize != sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            if (inData != NULL) gStream_Input_IsActive = (*((const UInt32*)inData)) != 0;
            return noErr;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            if (inDataSize != sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
            /* Only the fixed 48 kHz float format is supported; accept matching rates. */
            if (inData != NULL) {
                const AudioStreamBasicDescription* format = (const AudioStreamBasicDescription*)inData;
                if (format->mSampleRate != gDevice_SampleRate) return kAudioHardwareUnsupportedOperationError;
            }
            return noErr;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

/* -------------------------------------------------------------- IO functions */

static OSStatus BRoices_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    (void)inClientID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gPlugIn_StateMutex);
    if (gDevice_IOIsRunning == UINT64_MAX) {
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        return kAudioHardwareIllegalOperationError;
    } else if (gDevice_IOIsRunning == 0) {
        gDevice_IOIsRunning = 1;
        gDevice_NumberTimeStamps = 0;
        gDevice_AnchorSampleTime = 0;
        gDevice_AnchorHostTime = mach_absolute_time();
        gShmReadInitialized = false;
    } else {
        ++gDevice_IOIsRunning;
    }
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    return noErr;
}

static OSStatus BRoices_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    (void)inClientID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gPlugIn_StateMutex);
    if (gDevice_IOIsRunning == 0) {
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        return kAudioHardwareIllegalOperationError;
    } else if (gDevice_IOIsRunning == 1) {
        gDevice_IOIsRunning = 0;
    } else {
        --gDevice_IOIsRunning;
    }
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    return noErr;
}

static OSStatus BRoices_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed)
{
    (void)inClientID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gDevice_IOMutex);
    UInt64 currentHostTime = mach_absolute_time();
    Float64 hostTicksPerRingBuffer = gDevice_HostTicksPerFrame * (Float64)kDevice_RingBufferSize;
    Float64 hostTickOffset = ((Float64)(gDevice_NumberTimeStamps + 1)) * hostTicksPerRingBuffer;
    UInt64 nextHostTime = gDevice_AnchorHostTime + (UInt64)hostTickOffset;
    if (nextHostTime <= currentHostTime) ++gDevice_NumberTimeStamps;
    *outSampleTime = (Float64)gDevice_NumberTimeStamps * kDevice_RingBufferSize;
    *outHostTime = gDevice_AnchorHostTime + ((Float64)gDevice_NumberTimeStamps * hostTicksPerRingBuffer);
    *outSeed = 1;
    pthread_mutex_unlock(&gDevice_IOMutex);
    return noErr;
}

static OSStatus BRoices_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace)
{
    (void)inClientID;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    Boolean willDo = false;
    Boolean willDoInPlace = true;
    switch (inOperationID) {
        case kAudioServerPlugInIOOperationReadInput:
            willDo = true;
            willDoInPlace = true;
            break;
        default:
            break;
    }
    if (outWillDo != NULL) *outWillDo = willDo;
    if (outWillDoInPlace != NULL) *outWillDoInPlace = willDoInPlace;
    return noErr;
}

static OSStatus BRoices_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo)
{
    (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    return noErr;
}

static OSStatus BRoices_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo)
{
    (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    return noErr;
}

/* Attach to the shared memory segment produced by the BRoices app.
   Safe to call from the IO thread; retries cheaply if the segment is not
   available yet.  The segment is never unmapped once attached, so the app
   closing and recreating the segment is handled by checking the magic on
   each IO cycle and re-opening when it changes. */
static void BRoices_AttachSharedMemory(void)
{
    if (gShmHeader != NULL) {
        if (__atomic_load_n(&gShmHeader->magic, __ATOMIC_RELAXED) == BROICES_SHM_MAGIC) return;
        /* Segment was unlinked or replaced: drop our mapping and retry. */
        munmap(gShmBase, BROICES_SEGMENT_BYTES);
        gShmBase = NULL;
        gShmHeader = NULL;
        gShmRing = NULL;
        gShmReadInitialized = false;
    }
    int fd = shm_open(BROICES_SHM_PATH, O_RDONLY, 0);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < BROICES_SEGMENT_BYTES) {
        close(fd);
        return;
    }
    void* base = mmap(NULL, BROICES_SEGMENT_BYTES, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (base == MAP_FAILED) return;
    BRoicesShmHeader* header = (BRoicesShmHeader*)base;
    if (header->magic != BROICES_SHM_MAGIC ||
        header->version != BROICES_SHM_VERSION ||
        header->ringBits != BROICES_RING_BITS ||
        header->frameBytes != BROICES_CHANNELS * 4u) {
        munmap(base, BROICES_SEGMENT_BYTES);
        return;
    }
    gShmBase = base;
    gShmHeader = header;
    gShmRing = (float*)((uint8_t*)base + BROICES_DATA_OFFSET);
    gShmFd = -1;
    gShmReadInitialized = false;
}

static OSStatus BRoices_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer)
{
    (void)inClientID; (void)inIOCycleInfo; (void)ioSecondaryBuffer;
    if (inDriver != gAudioServerPlugInDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    if (inStreamObjectID != kObjectID_Stream_Input) return kAudioHardwareBadObjectError;
    if (inOperationID != kAudioServerPlugInIOOperationReadInput) return noErr;
    if (ioMainBuffer == NULL || inIOBufferFrameSize == 0) return noErr;

    const size_t frameBytes = BROICES_CHANNELS * sizeof(float);
    const size_t byteCount = (size_t)inIOBufferFrameSize * frameBytes;
    memset(ioMainBuffer, 0, byteCount);

    BRoices_AttachSharedMemory();
    if (gShmHeader == NULL || gShmRing == NULL) return noErr;

    if (__atomic_load_n(&gShmHeader->active, __ATOMIC_ACQUIRE) == 0) {
        /* App is not producing audio: deliver silence and resync. */
        gShmReadInitialized = false;
        return noErr;
    }
    uint64_t writeSeq = __atomic_load_n(&gShmHeader->writeSeq, __ATOMIC_ACQUIRE);
    if (writeSeq == gShmLastWriteSeq && !gShmReadInitialized) return noErr;
    gShmLastWriteSeq = writeSeq;

    if (!gShmReadInitialized) {
        /* Start at the freshest data minus a small target latency. */
        gShmReadSeq = writeSeq > BROICES_TARGET_LATENCY ? writeSeq - BROICES_TARGET_LATENCY : 0;
        gShmReadInitialized = true;
    }
    if (writeSeq < gShmReadSeq) gShmReadSeq = writeSeq;
    uint64_t available = writeSeq - gShmReadSeq;
    if (available > BROICES_RING_FRAMES - inIOBufferFrameSize) {
        /* Producer lapped us (or clock drift): jump to the freshest data. */
        gShmReadSeq = writeSeq > BROICES_TARGET_LATENCY ? writeSeq - BROICES_TARGET_LATENCY : 0;
        available = writeSeq - gShmReadSeq;
    }
    if (available < inIOBufferFrameSize) return noErr;

    float* out = (float*)ioMainBuffer;
    const uint64_t mask = BROICES_RING_MASK;
    for (UInt32 i = 0; i < inIOBufferFrameSize; ++i) {
        uint64_t slot = (gShmReadSeq + i) & mask;
        out[(size_t)i * 2] = gShmRing[(size_t)slot * 2];
        out[(size_t)i * 2 + 1] = gShmRing[(size_t)slot * 2 + 1];
    }
    gShmReadSeq += inIOBufferFrameSize;
    return noErr;
}
