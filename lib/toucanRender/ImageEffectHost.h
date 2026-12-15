// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#pragma once

#include <toucanRender/ImageEffect.h>

#include <OpenFX/ofxMemory.h>
#include <OpenFX/ofxMessage.h>
#include <OpenFX/ofxMultiThread.h>
#include <OpenFX/ofxParametricParam.h>
#include <OpenFX/ofxProgress.h>
#include <OpenFX/ofxTimeLine.h>

#include <ftk/Core/Context.h>

#include <OpenImageIO/imagebuf.h>

#include <filesystem>

namespace toucan
{
    //! Image effect host.
    class ImageEffectHost : public std::enable_shared_from_this<ImageEffectHost>
    {
    public:
        ImageEffectHost(
            const std::shared_ptr<ftk::Context>&,
            const std::vector<std::filesystem::path>& searchPath);

        ~ImageEffectHost();

        //! Create an image node.
        std::shared_ptr<IImageNode> createNode(
            const OTIO_NS::AnyDictionary&,
            const std::string& name,
            const std::vector<std::shared_ptr<IImageNode> >& = {},
            const ImageEffectInfo& = ImageEffectInfo());

    private:
        void _suiteInit();
        void _pluginInit(const std::vector<std::filesystem::path>& searchPath);

        static const void* _fetchSuite(OfxPropertySetHandle, const char* suiteName, int suiteVersion);
        static OfxStatus _getPropertySet(OfxImageEffectHandle, OfxPropertySetHandle*);
        static OfxStatus _getParamSet(OfxImageEffectHandle, OfxParamSetHandle*);
        static OfxStatus _paramDefine(OfxParamSetHandle, const char* paramType, const char* name, OfxPropertySetHandle*);
        static OfxStatus _paramGetHandle(OfxParamSetHandle, const char* name, OfxParamHandle*, OfxPropertySetHandle*);
        static OfxStatus _paramGetValue(OfxParamHandle, ...);
        static OfxStatus _paramGetValueAtTime(OfxParamHandle, OfxTime, ...);
        static OfxStatus _clipDefine(OfxImageEffectHandle, const char* name, OfxPropertySetHandle*);
        static OfxStatus _clipGetHandle(OfxImageEffectHandle, const char* name, OfxImageClipHandle*, OfxPropertySetHandle*);
        static OfxStatus _clipGetPropertySet(OfxImageClipHandle, OfxPropertySetHandle*);
        static OfxStatus _clipGetImage(OfxImageClipHandle, OfxTime, const OfxRectD*, OfxPropertySetHandle*);
        static OfxStatus _clipReleaseImage(OfxPropertySetHandle);
        static OfxStatus _clipGetRegionOfDefinition(OfxImageClipHandle, OfxTime, OfxRectD*);
        static OfxStatus _memoryAlloc(void* handle, size_t nBytes, void** allocatedData);
        static OfxStatus _memoryFree(void* allocatedData);
        static OfxStatus _multiThread(OfxThreadFunctionV1 func, unsigned int nThreads, void* customArg);
        static OfxStatus _multiThreadNumCPUs(unsigned int* nCPUs);
        static OfxStatus _multiThreadIndex(unsigned int* threadIndex);
        static int _multiThreadIsSpawnedThread();
        static OfxStatus _mutexCreate(OfxMutexHandle* mutex, int lockCount);
        static OfxStatus _mutexDestroy(const OfxMutexHandle mutex);
        static OfxStatus _mutexLock(const OfxMutexHandle mutex);
        static OfxStatus _mutexUnLock(const OfxMutexHandle mutex);
        static OfxStatus _mutexTryLock(const OfxMutexHandle mutex);
        static OfxStatus _message(void* handle, const char* messageType, const char* messageId, const char* format, ...);
        static OfxStatus _setPersistentMessage(void* handle, const char* messageType, const char* messageId, const char* format, ...);

        std::weak_ptr<ftk::Context> _context;
        PropertySet _propSet;
        OfxHost _host = {};
        OfxPropertySuiteV1 _propertySuite = {};
        OfxParameterSuiteV1 _parameterSuite = {};
        OfxImageEffectSuiteV1 _effectSuite = {};
        OfxMemorySuiteV1 _memorySuite = {};
        OfxMultiThreadSuiteV1 _multiThreadSuite = {};
        OfxMessageSuiteV1 _messageSuite = {};
        OfxMessageSuiteV2 _messageSuiteV2 = {};
        OfxProgressSuiteV1 _progressSuiteV1 = {};
        OfxProgressSuiteV2 _progressSuiteV2 = {};
        OfxTimeLineSuiteV1 _timeLineSuite = {};
        OfxParametricParameterSuiteV1 _parametricSuite = {};
        std::vector<ImageEffectPlugin> _plugins;
    };
}
