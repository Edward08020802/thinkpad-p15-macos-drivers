#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef kAudioDevicePropertyDeviceNameCFString
#define kAudioDevicePropertyDeviceNameCFString 'lnam'
#endif
#ifndef kAudioHardwarePropertyDevices
#define kAudioHardwarePropertyDevices 'dev#'
#endif

static IOUSBDeviceInterface **gUdev = NULL;
static IOUSBInterfaceInterface **gIface = NULL;
static Float64 gSampleRate = 48000.0;
static UInt32 gFramesPerBuffer = 512;
static AudioServerPlugInHostRef gHost = NULL;
static AudioObjectID gObjectID = 0x1000;

static OSStatus ThinkPad_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface) {
    CFUUIDRef uuid = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
    if (CFEqual(uuid, IUnknownUUID) || CFEqual(uuid, kAudioServerPlugInDriverInterfaceUUID)) {
        *outInterface = inDriver;
        CFRelease(uuid);
        return kAudioHardwareNoError;
    }
    CFRelease(uuid);
    return kAudioHardwareUnspecifiedError;
}
static ULONG ThinkPad_AddRef(void* inDriver) { return 1; }
static ULONG ThinkPad_Release(void* inDriver) { return 1; }

static OSStatus ThinkPad_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost) {
    gHost = inHost;
    CFMutableDictionaryRef match = IOServiceMatching(kIOUSBDeviceClassName);
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &it) == KERN_SUCCESS) {
        io_service_t dev;
        while ((dev = IOIteratorNext(it))) {
            CFNumberRef vidRef = IORegistryEntryCreateCFProperty(dev, CFSTR("idVendor"), kCFAllocatorDefault, 0);
            CFNumberRef pidRef = IORegistryEntryCreateCFProperty(dev, CFSTR("idProduct"), kCFAllocatorDefault, 0);
            int vid = 0, pid = 0;
            if (vidRef) { CFNumberGetValue(vidRef, kCFNumberIntType, &vid); CFRelease(vidRef); }
            if (pidRef) { CFNumberGetValue(pidRef, kCFNumberIntType, &pid); CFRelease(pidRef); }
            if (vid == 0x17ef && pid == 0x30b0) {
                IOCFPlugInInterface **plug = NULL;
                SInt32 score = 0;
                if (IOCreatePlugInInterfaceForService(dev, kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score) == KERN_SUCCESS && plug) {
                    (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID), (LPVOID *)&gUdev);
                    (*plug)->Release(plug);
                }
                IOObjectRelease(dev);
                break;
            }
            IOObjectRelease(dev);
        }
        IOObjectRelease(it);
    }
    if (gUdev) {
        (*gUdev)->USBDeviceOpen(gUdev);
        (*gUdev)->SetConfiguration(gUdev, 1);
        io_iterator_t intfIt = 0;
        IOUSBFindInterfaceRequest request = { .bInterfaceClass = 1, .bInterfaceSubClass = 2, .bInterfaceProtocol = 0x20, .bAlternateSetting = kIOUSBFindInterfaceDontCare };
        if ((*gUdev)->CreateInterfaceIterator(gUdev, &request, &intfIt) == KERN_SUCCESS) {
            io_service_t intfSvc;
            while ((intfSvc = IOIteratorNext(intfIt))) {
                IOCFPlugInInterface **ipg = NULL;
                SInt32 score = 0;
                if (IOCreatePlugInInterfaceForService(intfSvc, kIOUSBInterfaceUserClientTypeID, kIOCFPlugInInterfaceID, &ipg, &score) == KERN_SUCCESS && ipg) {
                    (*ipg)->QueryInterface(ipg, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID), (LPVOID *)&gIface);
                    (*ipg)->Release(ipg);
                    IOObjectRelease(intfSvc);
                    break;
                }
                IOObjectRelease(intfSvc);
            }
            IOObjectRelease(intfIt);
        }
        if (gIface) {
            (*gIface)->USBInterfaceOpen(gIface);
            (*gIface)->SetAlternateInterface(gIface, 1);
        }
    }
    if (gHost) {
        AudioObjectPropertyAddress addr = { kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
        gHost->PropertiesChanged(gHost, kAudioObjectPlugInObject, 1, &addr);
    }
    return kAudioHardwareNoError;
}

static OSStatus ThinkPad_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID) {
    *outDeviceObjectID = gObjectID;
    return kAudioHardwareNoError;
}
static OSStatus ThinkPad_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID) { return kAudioHardwareNoError; }
static OSStatus ThinkPad_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientPID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize) {
    if (inAddress->mSelector == kAudioObjectPropertyBaseClass || inAddress->mSelector == kAudioObjectPropertyClass) *outDataSize = sizeof(AudioClassID);
    else if (inAddress->mSelector == kAudioDevicePropertyDeviceNameCFString) *outDataSize = sizeof(CFStringRef);
    else if (inAddress->mSelector == kAudioDevicePropertyStreams) *outDataSize = sizeof(AudioObjectID);
    else if (inAddress->mSelector == kAudioHardwarePropertyDevices) *outDataSize = sizeof(AudioObjectID);
    else *outDataSize = sizeof(Float64);
    return kAudioHardwareNoError;
}
static OSStatus ThinkPad_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientPID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData) {
    if (inAddress->mSelector == kAudioObjectPropertyBaseClass || inAddress->mSelector == kAudioObjectPropertyClass) {
        *(AudioClassID*)outData = kAudioDeviceClassID;
        *outDataSize = sizeof(AudioClassID);
    } else if (inAddress->mSelector == kAudioDevicePropertyDeviceNameCFString) {
        *(CFStringRef*)outData = CFSTR("ThinkPad USB-C Dock Audio");
        *outDataSize = sizeof(CFStringRef);
    } else if (inAddress->mSelector == kAudioDevicePropertyStreams) {
        *(AudioObjectID*)outData = 0x1001;
        *outDataSize = sizeof(AudioObjectID);
    } else if (inAddress->mSelector == kAudioHardwarePropertyDevices) {
        *(AudioObjectID*)outData = gObjectID;
        *outDataSize = sizeof(AudioObjectID);
    } else if (inAddress->mSelector == kAudioDevicePropertyNominalSampleRate) {
        *(Float64*)outData = gSampleRate;
        *outDataSize = sizeof(Float64);
    }
    return kAudioHardwareNoError;
}
static OSStatus ThinkPad_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientPID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData) { return kAudioHardwareNoError; }
static OSStatus ThinkPad_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID) { return kAudioHardwareNoError; }
static OSStatus ThinkPad_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID) { return kAudioHardwareNoError; }
static OSStatus ThinkPad_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed) { *outSampleTime = 0; *outHostTime = mach_absolute_time(); *outSeed = 1; return kAudioHardwareNoError; }

static AudioServerPlugInDriverInterface gDriverInterface = {
    .QueryInterface = ThinkPad_QueryInterface, .AddRef = ThinkPad_AddRef, .Release = ThinkPad_Release,
    .Initialize = ThinkPad_Initialize, .CreateDevice = ThinkPad_CreateDevice, .DestroyDevice = ThinkPad_DestroyDevice,
    .GetPropertyDataSize = ThinkPad_GetPropertyDataSize, .GetPropertyData = ThinkPad_GetPropertyData, .SetPropertyData = ThinkPad_SetPropertyData,
    .StartIO = ThinkPad_StartIO, .StopIO = ThinkPad_StopIO, .GetZeroTimeStamp = ThinkPad_GetZeroTimeStamp
};
static AudioServerPlugInDriverInterface* gDriverInterfacePtr = &gDriverInterface;

AudioServerPlugInDriverInterface** ThinkPadAudioFactory(CFAllocatorRef allocator, CFUUIDRef typeUUID) {
    if (CFEqual(typeUUID, kAudioServerPlugInTypeUUID)) return &gDriverInterfacePtr;
    return NULL;
}
