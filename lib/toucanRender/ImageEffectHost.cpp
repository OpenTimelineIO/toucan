// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#include "ImageEffectHost.h"

#include "ImageEffect.h"

#include <ftk/Core/LogSystem.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

#if !defined(kOfxImageEffectPluginPropObsolete)
#define kOfxImageEffectPluginPropObsolete "OfxImageEffectPluginPropObsolete"
#endif

namespace toucan
{
    namespace
    {
        const std::string logPrefix = "toucan::ImageEffectHost";

        // The index of a thread that multiThread() spawned, and whether the
        // current thread is one.
        thread_local unsigned int threadIndex = 0;
        thread_local bool spawnedThread = false;

        // Where plugins' messages go.
        std::mutex logMutex;
        std::weak_ptr<ftk::LogSystem> logSystemWeak;

        void printLog(const std::string& prefix, const std::string& text, ftk::LogType type)
        {
            std::shared_ptr<ftk::LogSystem> logSystem;
            {
                std::lock_guard<std::mutex> lock(logMutex);
                logSystem = logSystemWeak.lock();
            }
            if (logSystem)
            {
                logSystem->print(prefix, text, type);
            }
            else
            {
                std::cerr << prefix << ": " << text << std::endl;
            }
        }

        void setStrings(PropertySet& props, const char* property, const std::vector<const char*>& values)
        {
            props.setStringN(property, static_cast<int>(values.size()), values.data());
        }

        // The bundle that holds a plugin binary, or the binary's directory.
        std::filesystem::path getBundlePath(const std::filesystem::path& path)
        {
            for (auto p = path.parent_path(); !p.empty() && p != p.root_path(); p = p.parent_path())
            {
                if (p.extension() == ".bundle")
                {
                    return p;
                }
            }
            return path.parent_path();
        }

        // What the host offers: a CPU-only, background host with no
        // interface and no tiles. Effects can read their inputs at other
        // times. Parameters animate
        // from keyframes in the OTIO metadata; strings, choices and booleans
        // step.
        void setHostProperties(PropertySet& props)
        {
            const int apiVersion[] = { 1, 4 };
            props.setIntN(kOfxPropAPIVersion, 2, apiVersion);
            props.setString(kOfxPropType, 0, kOfxTypeImageEffectHost);
            props.setString(kOfxPropName, 0, "io.opentimeline.toucan");
            props.setString(kOfxPropLabel, 0, "toucan");
            const int version[] = { toucan_VERSION_MAJOR, toucan_VERSION_MINOR, toucan_VERSION_PATCH };
            props.setIntN(kOfxPropVersion, 3, version);
            props.setString(kOfxPropVersionLabel, 0, toucan_VERSION);
            props.setInt(kOfxImageEffectHostPropIsBackground, 0, 1);
            props.setInt(kOfxImageEffectPropSupportsOverlays, 0, 0);
            props.setInt(kOfxImageEffectPropSupportsMultiResolution, 0, 0);
            props.setInt(kOfxImageEffectPropSupportsTiles, 0, 0);
            props.setInt(kOfxImageEffectPropTemporalClipAccess, 0, 1);
            setStrings(props, kOfxImageEffectPropSupportedComponents, {
                kOfxImageComponentRGBA,
                kOfxImageComponentRGB,
                kOfxImageComponentAlpha });
            setStrings(props, kOfxImageEffectPropSupportedContexts, {
                kOfxImageEffectContextGenerator,
                kOfxImageEffectContextFilter,
                kOfxImageEffectContextTransition });
            setStrings(props, kOfxImageEffectPropSupportedPixelDepths, {
                kOfxBitDepthByte,
                kOfxBitDepthShort,
                kOfxBitDepthHalf,
                kOfxBitDepthFloat });
            // The clips' depths are whatever the media is: a transition
            // between an 8-bit and a float image gets one of each.
            props.setInt(kOfxImageEffectPropSupportsMultipleClipDepths, 0, 1);
            props.setInt(kOfxImageEffectPropSupportsMultipleClipPARs, 0, 0);
            props.setInt(kOfxImageEffectPropSetableFrameRate, 0, 0);
            props.setInt(kOfxImageEffectPropSetableFielding, 0, 0);
            props.setInt(kOfxParamHostPropSupportsCustomInteract, 0, 0);
            props.setInt(kOfxParamHostPropSupportsStringAnimation, 0, 1);
            props.setInt(kOfxParamHostPropSupportsChoiceAnimation, 0, 1);
            props.setInt(kOfxParamHostPropSupportsBooleanAnimation, 0, 1);
            props.setInt(kOfxParamHostPropSupportsCustomAnimation, 0, 0);
            props.setInt(kOfxParamHostPropSupportsStrChoice, 0, 1);
            props.setInt(kOfxParamHostPropSupportsParametricAnimation, 0, 0);
            props.setInt(kOfxParamHostPropMaxParameters, 0, -1);
            props.setInt(kOfxParamHostPropMaxPages, 0, 0);
            const int pageRowColumnCount[] = { 0, 0 };
            props.setIntN(kOfxParamHostPropPageRowColumnCount, 2, pageRowColumnCount);
            props.setString(kOfxImageEffectPropOpenGLRenderSupported, 0, "false");
        }

        // The defaults the spec gives an effect descriptor, before the
        // plugin describes itself.
        void setDescriptorDefaults(PropertySet& props, const char* identifier, const std::filesystem::path& path)
        {
            props.setString(kOfxPropType, 0, kOfxTypeImageEffect);
            props.setString(kOfxPropLabel, 0, identifier);
            props.setString(kOfxPropShortLabel, 0, identifier);
            props.setString(kOfxPropLongLabel, 0, identifier);
            props.setInt(kOfxImageEffectPluginPropObsolete, 0, 0);
            setStrings(props, kOfxImageEffectPropSupportedContexts, {});
            props.setString(kOfxImageEffectPluginPropGrouping, 0, "");
            props.setInt(kOfxImageEffectPluginPropSingleInstance, 0, 0);
            props.setString(kOfxImageEffectPluginRenderThreadSafety, 0, kOfxImageEffectRenderInstanceSafe);
            props.setInt(kOfxImageEffectPluginPropHostFrameThreading, 0, 1);
            props.setPointer(kOfxImageEffectPluginPropOverlayInteractV1, 0, nullptr);
            props.setPointer(kOfxImageEffectPluginPropOverlayInteractV2, 0, nullptr);
            props.setInt(kOfxImageEffectPropSupportsMultiResolution, 0, 1);
            props.setInt(kOfxImageEffectPropSupportsTiles, 0, 1);
            props.setInt(kOfxImageEffectPropTemporalClipAccess, 0, 0);
            setStrings(props, kOfxImageEffectPropSupportedPixelDepths, {});
            props.setInt(kOfxImageEffectPluginPropFieldRenderTwiceAlways, 0, 1);
            props.setInt(kOfxImageEffectPropSupportsMultipleClipDepths, 0, 0);
            props.setInt(kOfxImageEffectPropSupportsMultipleClipPARs, 0, 0);
            setStrings(props, kOfxImageEffectPropClipPreferencesSlaveParam, {});
            props.setString(kOfxImageEffectPropOpenGLRenderSupported, 0, "false");
            props.setInt(kOfxImageEffectInstancePropSequentialRender, 0, 0);
            props.setString(kOfxPluginPropFilePath, 0, path.string().c_str());
        }

        // The defaults the spec gives a clip descriptor.
        void setClipDescriptorDefaults(PropertySet& props, const char* name)
        {
            props.setString(kOfxPropType, 0, kOfxTypeClip);
            props.setString(kOfxPropName, 0, name);
            props.setString(kOfxPropLabel, 0, name);
            props.setString(kOfxPropShortLabel, 0, name);
            props.setString(kOfxPropLongLabel, 0, name);
            setStrings(props, kOfxImageEffectPropSupportedComponents, {});
            props.setInt(kOfxImageEffectPropTemporalClipAccess, 0, 0);
            props.setInt(kOfxImageClipPropOptional, 0, 0);
            props.setString(kOfxImageClipPropFieldExtraction, 0, kOfxImageFieldDoubled);
            props.setInt(kOfxImageClipPropIsMask, 0, 0);
            props.setInt(kOfxImageEffectPropSupportsTiles, 0, 1);
        }

        std::string formatMessage(const char* format, va_list args)
        {
            std::string out;
            if (format)
            {
                va_list argsCopy;
                va_copy(argsCopy, args);
                const int size = std::vsnprintf(nullptr, 0, format, argsCopy);
                va_end(argsCopy);
                if (size > 0)
                {
                    out.resize(size + 1);
                    std::vsnprintf(out.data(), out.size(), format, args);
                    out.resize(size);
                }
            }
            return out;
        }

        // Messages go to the log, under the plugin's identifier. There is no
        // interface, so no one to answer a question.
        OfxStatus printMessage(void* handle, const char* messageType, const char* format, va_list args)
        {
            std::string prefix = "OpenFX";
            const ImageEffectHandle* effect = (const ImageEffectHandle*)handle;
            if (effect && effect->plugin && effect->plugin->ofxPlugin)
            {
                prefix += std::string(" ") + effect->plugin->ofxPlugin->pluginIdentifier;
            }
            std::string text = formatMessage(format, args);
            ftk::LogType type = ftk::LogType::Message;
            const std::string kind = messageType ? messageType : "";
            OfxStatus out = kOfxStatOK;
            if (kOfxMessageError == kind || kOfxMessageFatal == kind)
            {
                type = ftk::LogType::Error;
            }
            else if (kOfxMessageWarning == kind)
            {
                type = ftk::LogType::Warning;
            }
            else if (kOfxMessageQuestion == kind)
            {
                type = ftk::LogType::Warning;
                text += " (a question, with no one to answer it)";
                out = kOfxStatFailed;
            }
            printLog(prefix, text, type);
            return out;
        }

        typedef std::vector<std::pair<double, double> > Curve;

        // A parametric parameter's curve, if the index is in its dimension.
        Curve* getCurve(OfxParamHandle handle, int curveIndex)
        {
            ImageEffectParam* param = (ImageEffectParam*)handle;
            if (!param || param->type != kOfxParamTypeParametric)
                return nullptr;
            int dimension = 1;
            param->props.getInt(kOfxParamPropParametricDimension, 0, &dimension);
            if (curveIndex < 0 || curveIndex >= dimension)
                return nullptr;
            if (param->curves.size() < static_cast<size_t>(dimension))
            {
                param->curves.resize(dimension);
            }
            return &param->curves[curveIndex];
        }

        void sortCurve(Curve& curve)
        {
            std::sort(curve.begin(), curve.end(),
                [](const std::pair<double, double>& a, const std::pair<double, double>& b)
                {
                    return a.first < b.first;
                });
        }

        // A short or long label the plugin left at the default follows the
        // label it gave.
        void setLabels(PropertySet& props, const char* identifier)
        {
            char* label = nullptr;
            props.getString(kOfxPropLabel, 0, &label);
            const std::string s = label ? label : identifier;
            for (const char* property : { kOfxPropShortLabel, kOfxPropLongLabel })
            {
                char* value = nullptr;
                props.getString(property, 0, &value);
                if (!value || 0 == strcmp(value, identifier))
                {
                    props.setString(property, 0, s.c_str());
                }
            }
        }
    }

    ImageEffectHost::ImageEffectHost(
        const std::shared_ptr<ftk::Context>& context,
        const std::vector<std::filesystem::path>& searchPath) :
        _context(context)
    {
        _propSet.setPointer("host", 0, this);
        setHostProperties(_propSet);
        {
            std::lock_guard<std::mutex> lock(logMutex);
            logSystemWeak = context->getSystem<ftk::LogSystem>();
        }

        _host.host = (OfxPropertySetHandle)&_propSet;
        _host.fetchSuite = &_fetchSuite;

        _suiteInit();
        _pluginInit(searchPath);
    }

    ImageEffectHost::~ImageEffectHost()
    {
        for (const auto& plugin : _plugins)
        {
            OfxStatus ofxStatus = plugin.ofxPlugin->mainEntry(
                kOfxActionUnload,
                nullptr,
                nullptr,
                nullptr);
        }
    }

    std::shared_ptr<IImageNode> ImageEffectHost::createNode(
        const OTIO_NS::AnyDictionary& metaData,
        const std::string& name,
        const std::vector<std::shared_ptr<IImageNode> >& inputs,
        const ImageEffectInfo& info)
    {
        std::shared_ptr<IImageNode> out;
        for (auto& plugin : _plugins)
        {
            if (name == plugin.ofxPlugin->pluginIdentifier)
            {
                // The instance of what the effect belongs to, if it has one
                // already.
                size_t inputCount = 0;
                for (const auto& input : inputs)
                {
                    if (input)
                    {
                        ++inputCount;
                    }
                }
                std::shared_ptr<ImageEffectInstance> instance;
                if (info.instances && info.owner)
                {
                    instance = info.instances->get(info.owner, &plugin, inputCount);
                }
                if (!instance)
                {
                    instance = createImageEffectInstance(shared_from_this(), plugin, metaData, inputs, info);
                    if (info.instances && info.owner)
                    {
                        info.instances->add(info.owner, &plugin, inputCount, instance);
                    }
                }
                out = std::make_shared<ImageEffectNode>(plugin, instance, metaData, name, inputs, info);
                break;
            }
        }
        return out;
    }

    namespace
    {
        // Variadic, so not lambdas.
        OfxStatus putParamDoubles(OfxParamHandle, const std::vector<double>&, va_list);

        OfxStatus paramGetDerivative(OfxParamHandle handle, OfxTime time, ...)
        {
            if (!handle)
                return kOfxStatErrBadHandle;
            va_list args;
            va_start(args, time);
            const OfxStatus out = putParamDoubles(
                handle,
                getParamDerivative(*(const ImageEffectParam*)handle, time),
                args);
            va_end(args);
            return out;
        }

        OfxStatus paramGetIntegral(OfxParamHandle handle, OfxTime time1, OfxTime time2, ...)
        {
            if (!handle)
                return kOfxStatErrBadHandle;
            va_list args;
            va_start(args, time2);
            const OfxStatus out = putParamDoubles(
                handle,
                getParamIntegral(*(const ImageEffectParam*)handle, time1, time2),
                args);
            va_end(args);
            return out;
        }
        OfxStatus paramSetValue(OfxParamHandle, ...) { return kOfxStatErrUnsupported; }
        OfxStatus paramSetValueAtTime(OfxParamHandle, OfxTime, ...) { return kOfxStatErrUnsupported; }
    }

    void ImageEffectHost::_suiteInit()
    {
        _propertySuite.propSetPointer = &PropertySet::setPointer;
        _propertySuite.propSetString = &PropertySet::setString;
        _propertySuite.propSetDouble = &PropertySet::setDouble;
        _propertySuite.propSetInt = &PropertySet::setInt;
        _propertySuite.propSetPointerN = &PropertySet::setPointerN;
        _propertySuite.propSetStringN = &PropertySet::setStringN;
        _propertySuite.propSetDoubleN = &PropertySet::setDoubleN;
        _propertySuite.propSetIntN = &PropertySet::setIntN;
        _propertySuite.propGetPointer = &PropertySet::getPointer;
        _propertySuite.propGetString = &PropertySet::getString;
        _propertySuite.propGetDouble = &PropertySet::getDouble;
        _propertySuite.propGetInt = &PropertySet::getInt;
        _propertySuite.propGetPointerN = &PropertySet::getPointerN;
        _propertySuite.propGetStringN = &PropertySet::getStringN;
        _propertySuite.propGetDoubleN = &PropertySet::getDoubleN;
        _propertySuite.propGetIntN = &PropertySet::getIntN;
        _propertySuite.propReset = &PropertySet::reset;
        _propertySuite.propGetDimension = &PropertySet::getDimension;

        // Parameters animate from keyframes in the OTIO metadata. A plugin
        // cannot set values or keys; the functions toucan does not support
        // return an error rather than leaving the plugin a null pointer.
        _parameterSuite.paramDefine = &_paramDefine;
        _parameterSuite.paramGetHandle = &_paramGetHandle;
        _parameterSuite.paramSetGetPropertySet = [](OfxParamSetHandle paramSet, OfxPropertySetHandle* propHandle) -> OfxStatus
        {
            // The parameter set is the effect, and shares its properties.
            return _getPropertySet((OfxImageEffectHandle)paramSet, propHandle);
        };
        _parameterSuite.paramGetPropertySet = [](OfxParamHandle param, OfxPropertySetHandle* propHandle) -> OfxStatus
        {
            if (!param || !propHandle)
                return kOfxStatErrBadHandle;
            *propHandle = (OfxPropertySetHandle)&((ImageEffectParam*)param)->props;
            return kOfxStatOK;
        };
        _parameterSuite.paramGetValue = &_paramGetValue;
        _parameterSuite.paramGetValueAtTime = &_paramGetValueAtTime;
        _parameterSuite.paramGetDerivative = &paramGetDerivative;
        _parameterSuite.paramGetIntegral = &paramGetIntegral;
        _parameterSuite.paramSetValue = &paramSetValue;
        _parameterSuite.paramSetValueAtTime = &paramSetValueAtTime;
        _parameterSuite.paramGetNumKeys = [](OfxParamHandle handle, unsigned int* numberOfKeys) -> OfxStatus
        {
            const ImageEffectParam* param = (const ImageEffectParam*)handle;
            if (!param || !numberOfKeys)
                return kOfxStatErrBadHandle;
            *numberOfKeys = param->animates ? static_cast<unsigned int>(param->keys.size()) : 0;
            return kOfxStatOK;
        };
        _parameterSuite.paramGetKeyTime = [](OfxParamHandle handle, unsigned int nth, OfxTime* time) -> OfxStatus
        {
            const ImageEffectParam* param = (const ImageEffectParam*)handle;
            if (!param || !time)
                return kOfxStatErrBadHandle;
            if (!param->animates || nth >= param->keys.size())
                return kOfxStatErrBadIndex;
            *time = param->keys[nth].first;
            return kOfxStatOK;
        };
        _parameterSuite.paramGetKeyIndex = [](OfxParamHandle handle, OfxTime time, int direction, int* index) -> OfxStatus
        {
            // A key at the time, or the nearest before or after it.
            const ImageEffectParam* param = (const ImageEffectParam*)handle;
            if (!param || !index)
                return kOfxStatErrBadHandle;
            const double delta = 1e-6;
            const int n = param->animates ? static_cast<int>(param->keys.size()) : 0;
            if (0 == direction)
            {
                for (int i = 0; i < n; ++i)
                {
                    if (std::fabs(param->keys[i].first - time) <= delta)
                    {
                        *index = i;
                        return kOfxStatOK;
                    }
                }
            }
            else if (direction < 0)
            {
                for (int i = n - 1; i >= 0; --i)
                {
                    if (param->keys[i].first < time - delta)
                    {
                        *index = i;
                        return kOfxStatOK;
                    }
                }
            }
            else
            {
                for (int i = 0; i < n; ++i)
                {
                    if (param->keys[i].first > time + delta)
                    {
                        *index = i;
                        return kOfxStatOK;
                    }
                }
            }
            return kOfxStatFailed;
        };
        _parameterSuite.paramDeleteKey = [](OfxParamHandle handle, OfxTime time) -> OfxStatus
        {
            ImageEffectParam* param = (ImageEffectParam*)handle;
            if (!param)
                return kOfxStatErrBadHandle;
            for (auto i = param->keys.begin(); i != param->keys.end(); ++i)
            {
                if (std::fabs(i->first - time) <= 1e-6)
                {
                    param->keys.erase(i);
                    return kOfxStatOK;
                }
            }
            return kOfxStatErrBadIndex;
        };
        _parameterSuite.paramDeleteAllKeys = [](OfxParamHandle handle) -> OfxStatus
        {
            ImageEffectParam* param = (ImageEffectParam*)handle;
            if (!param)
                return kOfxStatErrBadHandle;
            param->keys.clear();
            return kOfxStatOK;
        };
        _parameterSuite.paramCopy = [](OfxParamHandle, OfxParamHandle, OfxTime, const OfxRangeD*) -> OfxStatus
            { return kOfxStatErrUnsupported; };
        _parameterSuite.paramEditBegin = [](OfxParamSetHandle, const char*) -> OfxStatus
            { return kOfxStatErrUnsupported; };
        _parameterSuite.paramEditEnd = [](OfxParamSetHandle) -> OfxStatus
            { return kOfxStatErrUnsupported; };

        _effectSuite.getPropertySet = &_getPropertySet;
        _effectSuite.getParamSet = &_getParamSet;
        _effectSuite.clipDefine = &_clipDefine;
        _effectSuite.clipGetHandle = &_clipGetHandle;
        _effectSuite.clipGetPropertySet = &_clipGetPropertySet;
        _effectSuite.clipGetImage = &_clipGetImage;
        _effectSuite.clipReleaseImage = &_clipReleaseImage;
        _effectSuite.clipGetRegionOfDefinition = &_clipGetRegionOfDefinition;
        _effectSuite.abort = [](OfxImageEffectHandle) -> int { return 0; };
        _effectSuite.imageMemoryAlloc = [](OfxImageEffectHandle, size_t, OfxImageMemoryHandle*) -> OfxStatus
            { return kOfxStatErrUnsupported; };
        _effectSuite.imageMemoryFree = [](OfxImageMemoryHandle) -> OfxStatus
            { return kOfxStatErrUnsupported; };
        _effectSuite.imageMemoryLock = [](OfxImageMemoryHandle, void**) -> OfxStatus
            { return kOfxStatErrUnsupported; };
        _effectSuite.imageMemoryUnlock = [](OfxImageMemoryHandle) -> OfxStatus
            { return kOfxStatErrUnsupported; };

        _memorySuite.memoryAlloc = &_memoryAlloc;
        _memorySuite.memoryFree = &_memoryFree;

        _multiThreadSuite.multiThread = &_multiThread;
        _multiThreadSuite.multiThreadNumCPUs = &_multiThreadNumCPUs;
        _multiThreadSuite.multiThreadIndex = &_multiThreadIndex;
        _multiThreadSuite.multiThreadIsSpawnedThread = &_multiThreadIsSpawnedThread;
        _multiThreadSuite.mutexCreate = &_mutexCreate;
        _multiThreadSuite.mutexDestroy = &_mutexDestroy;
        _multiThreadSuite.mutexLock = &_mutexLock;
        _multiThreadSuite.mutexUnLock = &_mutexUnLock;
        _multiThreadSuite.mutexTryLock = &_mutexTryLock;

        _messageSuite.message = &_message;
        _messageSuiteV2.message = &_message;
        _messageSuiteV2.setPersistentMessage = &_setPersistentMessage;
        _messageSuiteV2.clearPersistentMessage = [](void*) -> OfxStatus
            { return kOfxStatOK; };

        // There is no progress bar to show.
        _progressSuiteV1.progressStart = [](void* instance, const char*) -> OfxStatus
            { return instance ? kOfxStatOK : kOfxStatErrBadHandle; };
        _progressSuiteV1.progressUpdate = [](void* instance, double) -> OfxStatus
            { return instance ? kOfxStatOK : kOfxStatErrBadHandle; };
        _progressSuiteV1.progressEnd = [](void* instance) -> OfxStatus
            { return instance ? kOfxStatOK : kOfxStatErrBadHandle; };
        _progressSuiteV2.progressStart = [](void* instance, const char*, const char*) -> OfxStatus
            { return instance ? kOfxStatOK : kOfxStatErrBadHandle; };
        _progressSuiteV2.progressUpdate = _progressSuiteV1.progressUpdate;
        _progressSuiteV2.progressEnd = _progressSuiteV1.progressEnd;

        // The timeline is the instance's: it can be read, not moved.
        _timeLineSuite.getTime = [](void* instance, double* time) -> OfxStatus
        {
            const ImageEffectHandle* handle = (const ImageEffectHandle*)instance;
            if (!handle || !handle->instance || !time)
                return kOfxStatErrBadHandle;
            *time = handle->instance->time;
            return kOfxStatOK;
        };
        _timeLineSuite.gotoTime = [](void* instance, double) -> OfxStatus
        {
            const ImageEffectHandle* handle = (const ImageEffectHandle*)instance;
            return handle && handle->instance ? kOfxStatFailed : kOfxStatErrBadHandle;
        };
        _timeLineSuite.getTimeBounds = [](void* instance, double* firstTime, double* lastTime) -> OfxStatus
        {
            const ImageEffectHandle* handle = (const ImageEffectHandle*)instance;
            if (!handle || !handle->instance || !firstTime || !lastTime)
                return kOfxStatErrBadHandle;
            *firstTime = handle->instance->firstTime;
            *lastTime = handle->instance->lastTime;
            return kOfxStatOK;
        };

        // Parametric parameters: curves that do not animate, so the time is
        // not used.
        _parametricSuite.parametricParamGetValue = [](OfxParamHandle param, int curveIndex, OfxTime, double position, double* value) -> OfxStatus
        {
            const Curve* curve = getCurve(param, curveIndex);
            if (!curve || !value)
                return kOfxStatErrBadHandle;
            *value = evaluateMonotoneCubic(*curve, position);
            return kOfxStatOK;
        };
        _parametricSuite.parametricParamGetNControlPoints = [](OfxParamHandle param, int curveIndex, double, int* count) -> OfxStatus
        {
            const Curve* curve = getCurve(param, curveIndex);
            if (!curve || !count)
                return kOfxStatErrBadHandle;
            *count = static_cast<int>(curve->size());
            return kOfxStatOK;
        };
        _parametricSuite.parametricParamGetNthControlPoint = [](OfxParamHandle param, int curveIndex, double, int nth, double* key, double* value) -> OfxStatus
        {
            const Curve* curve = getCurve(param, curveIndex);
            if (!curve || !key || !value)
                return kOfxStatErrBadHandle;
            if (nth < 0 || nth >= static_cast<int>(curve->size()))
                return kOfxStatErrBadIndex;
            *key = (*curve)[nth].first;
            *value = (*curve)[nth].second;
            return kOfxStatOK;
        };
        _parametricSuite.parametricParamSetNthControlPoint = [](OfxParamHandle param, int curveIndex, double, int nth, double key, double value, bool) -> OfxStatus
        {
            Curve* curve = getCurve(param, curveIndex);
            if (!curve)
                return kOfxStatErrBadHandle;
            if (nth < 0 || nth >= static_cast<int>(curve->size()))
                return kOfxStatErrBadIndex;
            (*curve)[nth] = { key, value };
            sortCurve(*curve);
            return kOfxStatOK;
        };
        _parametricSuite.parametricParamAddControlPoint = [](OfxParamHandle param, int curveIndex, double, double key, double value, bool) -> OfxStatus
        {
            Curve* curve = getCurve(param, curveIndex);
            if (!curve)
                return kOfxStatErrBadHandle;
            // A point at the same key is replaced.
            for (auto& point : *curve)
            {
                if (std::fabs(point.first - key) <= 1e-9 * std::max(1.0, std::fabs(key)))
                {
                    point.second = value;
                    return kOfxStatOK;
                }
            }
            curve->push_back({ key, value });
            sortCurve(*curve);
            return kOfxStatOK;
        };
        _parametricSuite.parametricParamDeleteControlPoint = [](OfxParamHandle param, int curveIndex, int nth) -> OfxStatus
        {
            Curve* curve = getCurve(param, curveIndex);
            if (!curve)
                return kOfxStatErrBadHandle;
            if (nth < 0 || nth >= static_cast<int>(curve->size()))
                return kOfxStatErrBadIndex;
            curve->erase(curve->begin() + nth);
            return kOfxStatOK;
        };
        _parametricSuite.parametricParamDeleteAllControlPoints = [](OfxParamHandle param, int curveIndex) -> OfxStatus
        {
            Curve* curve = getCurve(param, curveIndex);
            if (!curve)
                return kOfxStatErrBadHandle;
            curve->clear();
            return kOfxStatOK;
        };
    }

    void ImageEffectHost::_pluginInit(const std::vector<std::filesystem::path>& searchPath)
    {
        // Find the plugins.
        auto logSystem = _context.lock()->getSystem<ftk::LogSystem>();
        logSystem->print(logPrefix, "Searching for plugins...");
        std::vector<std::filesystem::path> pluginPaths;
        for (const auto& path : searchPath)
        {
            {
                std::stringstream ss;
                ss << "  Search path: " << path.string();
                logSystem->print(logPrefix, ss.str());
            }
            findPlugins(path, pluginPaths);
        }
        if (pluginPaths.empty())
        {
            logSystem->print(logPrefix, "  No plugins found");
        }

        // Load the plugins.
        if (!pluginPaths.empty())
        {
            logSystem->print(logPrefix, "Loading plugins...");
        }
        for (const auto& path : pluginPaths)
        {
            {
                std::stringstream ss;
                ss << "  Path: " << path.string();
                logSystem->print(logPrefix, ss.str());
            }
            try
            {
                auto plugin = std::make_shared<Plugin>(path);
                const int pluginCount = plugin->getCount();
                for (int i = 0; i < pluginCount; ++i)
                {
                    OfxPlugin* ofxPlugin = plugin->getPlugin(i);
                    if (strcmp(ofxPlugin->pluginApi, kOfxImageEffectPluginApi) == 0)
                    {
                        ofxPlugin->setHost(&_host);
                        OfxStatus ofxStatus = ofxPlugin->mainEntry(
                            kOfxActionLoad,
                            nullptr,
                            nullptr,
                            nullptr);
                        switch (ofxStatus)
                        {
                        case kOfxStatOK:
                        case kOfxStatReplyDefault:
                        {
                            _plugins.push_back({ plugin, ofxPlugin, getBundlePath(path) });
                            const std::string prefix = std::string("OpenFX ") + ofxPlugin->pluginIdentifier;
                            auto logged = std::make_shared<std::pair<std::mutex, std::set<std::string> > >();
                            _plugins.back().logError = [prefix, logged](const std::string& text)
                            {
                                {
                                    std::lock_guard<std::mutex> lock(logged->first);
                                    if (!logged->second.insert(text).second)
                                        return;
                                }
                                printLog(prefix, text, ftk::LogType::Error);
                            };
                            break;
                        }
                        case kOfxStatErrFatal:
                        {
                            std::stringstream ss;
                            ss << "Fatal error in plugin: " << path.string();
                            throw std::runtime_error(ss.str());
                            break;
                        }
                        default:
                        {
                            std::stringstream ss;
                            ss << "Plugin " << ofxPlugin->pluginIdentifier << " failed to load, status " <<
                                ofxStatus << ": " << path.string();
                            logSystem->print(logPrefix, ss.str(), ftk::LogType::Error);
                            break;
                        }
                        }
                    }
                }
            }
            catch (const std::exception& e)
            {
                std::cout << "ERROR: " << e.what() << std::endl;
            }
        }

        // Initialize the plugins.
        if (!_plugins.empty())
        {
            logSystem->print(logPrefix, "Initializing plugins...");
        }
        for (auto& plugin : _plugins)
        {
            {
                std::stringstream ss;
                ss << "  Plugin: " << plugin.ofxPlugin->pluginIdentifier;
                logSystem->print(logPrefix, ss.str());
            }
            ImageEffectHandle handle = { &plugin };
            setDescriptorDefaults(plugin.propSet, plugin.ofxPlugin->pluginIdentifier, plugin.path);
            OfxStatus ofxStatus = plugin.ofxPlugin->mainEntry(
                kOfxActionDescribe,
                &handle,
                nullptr,
                nullptr);
            int contextCount = 0;
            plugin.propSet.getDimension(kOfxImageEffectPropSupportedContexts, &contextCount);
            for (int i = 0; i < contextCount; ++i)
            {
                char* context = nullptr;
                plugin.propSet.getString(kOfxImageEffectPropSupportedContexts, i, &context);
                if (context)
                {
                    plugin.contexts.push_back(context);
                    PropertySet propSet;
                    propSet.setString(kOfxImageEffectPropContext, 0, context);
                    {
                        std::stringstream ss;
                        ss << "    Context: " << context;
                        logSystem->print(logPrefix, ss.str());
                    }
                    ofxStatus = plugin.ofxPlugin->mainEntry(
                        kOfxImageEffectActionDescribeInContext,
                        &handle,
                        (OfxPropertySetHandle)&propSet,
                        nullptr);
                }
            }
            setLabels(plugin.propSet, plugin.ofxPlugin->pluginIdentifier);
            for (const auto& param : plugin.paramTypes)
            {
                std::stringstream ss;
                ss << "    \"" << param.first << "\": " << param.second;
                logSystem->print(logPrefix, ss.str());
            }
        }
    }

    const void* ImageEffectHost::_fetchSuite(OfxPropertySetHandle handle, const char* suiteName, int suiteVersion)
    {
        const void* out = nullptr;
        
        PropertySet* hostPropSet = (PropertySet*)handle;
        ImageEffectHost* host = nullptr;
        hostPropSet->getPointer("host", 0, (void**)&host);

        if (strcmp(suiteName, kOfxPropertySuite) == 0)
        {
            out = &host->_propertySuite;
        }
        else if (strcmp(suiteName, kOfxParameterSuite) == 0)
        {
            out = &host->_parameterSuite;
        }
        else if (strcmp(suiteName, kOfxImageEffectSuite) == 0)
        {
            out = &host->_effectSuite;
        }
        else if (strcmp(suiteName, kOfxMemorySuite) == 0 && 1 == suiteVersion)
        {
            out = &host->_memorySuite;
        }
        else if (strcmp(suiteName, kOfxMultiThreadSuite) == 0 && 1 == suiteVersion)
        {
            out = &host->_multiThreadSuite;
        }
        else if (strcmp(suiteName, kOfxMessageSuite) == 0 && 1 == suiteVersion)
        {
            out = &host->_messageSuite;
        }
        else if (strcmp(suiteName, kOfxMessageSuite) == 0 && 2 == suiteVersion)
        {
            out = &host->_messageSuiteV2;
        }
        else if (strcmp(suiteName, kOfxProgressSuite) == 0 && 1 == suiteVersion)
        {
            out = &host->_progressSuiteV1;
        }
        else if (strcmp(suiteName, kOfxProgressSuite) == 0 && 2 == suiteVersion)
        {
            out = &host->_progressSuiteV2;
        }
        else if (strcmp(suiteName, kOfxTimeLineSuite) == 0 && 1 == suiteVersion)
        {
            out = &host->_timeLineSuite;
        }
        else if (strcmp(suiteName, kOfxParametricParameterSuite) == 0 && 1 == suiteVersion)
        {
            out = &host->_parametricSuite;
        }
        return out;
    }
    
    OfxStatus ImageEffectHost::_getPropertySet(OfxImageEffectHandle effectHandle, OfxPropertySetHandle* propHandle)
    {
        ImageEffectHandle* handle = (ImageEffectHandle*)effectHandle;
        if (!handle || !propHandle)
            return kOfxStatErrBadHandle;
        *propHandle = handle->instance ?
            (OfxPropertySetHandle)&handle->instance->propSet :
            (OfxPropertySetHandle)&handle->plugin->propSet;
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_getParamSet(OfxImageEffectHandle effectHandle, OfxParamSetHandle* paramHandle)
    {
        *paramHandle = (OfxParamSetHandle)effectHandle;
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_paramDefine(OfxParamSetHandle effectHandle, const char* paramType, const char* name, OfxPropertySetHandle* propHandle)
    {
        ImageEffectHandle* handle = (ImageEffectHandle*)effectHandle;
        if (!handle || !paramType || !name)
            return kOfxStatErrBadHandle;
        handle->plugin->paramTypes[name] = paramType;
        // A parameter defined again in another context keeps what the
        // plugin set.
        const auto i = handle->plugin->paramDefs.try_emplace(name);
        if (i.second)
        {
            i.first->second.type = paramType;
            auto& props = i.first->second.props;
            props.setString(kOfxPropType, 0, kOfxTypeParameter);
            props.setString(kOfxPropName, 0, name);
            props.setString(kOfxPropLabel, 0, name);
            props.setString(kOfxPropShortLabel, 0, name);
            props.setString(kOfxPropLongLabel, 0, name);
            props.setString(kOfxParamPropType, 0, paramType);
            props.setInt(kOfxParamPropSecret, 0, 0);
            props.setInt(kOfxParamPropEnabled, 0, 1);
            props.setString(kOfxParamPropHint, 0, "");
            props.setString(kOfxParamPropScriptName, 0, name);
            props.setString(kOfxParamPropParent, 0, "");
            props.setInt(kOfxParamPropAnimates, 0, 1);
            if (0 == strcmp(paramType, kOfxParamTypeDouble) ||
                0 == strcmp(paramType, kOfxParamTypeDouble2D) ||
                0 == strcmp(paramType, kOfxParamTypeDouble3D))
            {
                props.setString(kOfxParamPropDoubleType, 0, kOfxParamDoubleTypePlain);
                props.setString(kOfxParamPropDefaultCoordinateSystem, 0, kOfxParamCoordinatesCanonical);
            }
            else if (0 == strcmp(paramType, kOfxParamTypeParametric))
            {
                props.setInt(kOfxParamPropParametricDimension, 0, 1);
                const double range[] = { 0.0, 1.0 };
                props.setDoubleN(kOfxParamPropParametricRange, 2, range);
                props.setPointer(kOfxParamPropParametricInteractBackground, 0, nullptr);
            }
        }
        if (propHandle)
        {
            *propHandle = (OfxPropertySetHandle)&i.first->second.props;
        }
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_paramGetHandle(OfxParamSetHandle effectHandle, const char* name, OfxParamHandle* paramHandle, OfxPropertySetHandle* propHandle)
    {
        ImageEffectHandle* handle = (ImageEffectHandle*)effectHandle;
        if (!handle || !name || !paramHandle)
            return kOfxStatErrBadHandle;
        if (!handle->instance)
        {
            // In a describe action the handle is the definition, where a
            // parametric parameter's default curves are set.
            const auto i = handle->plugin->paramDefs.find(name);
            const bool found = i != handle->plugin->paramDefs.end();
            *paramHandle = found ? (OfxParamHandle)&i->second : nullptr;
            if (propHandle)
            {
                *propHandle = found ? (OfxPropertySetHandle)&i->second.props : nullptr;
            }
            return found ? kOfxStatOK : kOfxStatErrUnknown;
        }
        auto i = handle->instance->params.find(name);
        if (i == handle->instance->params.end())
        {
            *paramHandle = nullptr;
            if (propHandle)
            {
                *propHandle = nullptr;
            }
            return kOfxStatErrUnknown;
        }
        *paramHandle = (OfxParamHandle)&i->second;
        if (propHandle)
        {
            *propHandle = (OfxPropertySetHandle)&i->second.props;
        }
        return kOfxStatOK;
    }

    namespace
    {
        // How many values a parameter type carries, and whether the plugin
        // reads them as doubles, ints or strings.
        struct ParamShape
        {
            int count = 0;
            enum { Double, Int, String } kind = Double;
        };

        ParamShape getParamShape(const std::string& type)
        {
            ParamShape out;
            if (kOfxParamTypeDouble == type) { out.count = 1; }
            else if (kOfxParamTypeDouble2D == type) { out.count = 2; }
            else if (kOfxParamTypeDouble3D == type) { out.count = 3; }
            else if (kOfxParamTypeRGB == type) { out.count = 3; }
            else if (kOfxParamTypeRGBA == type) { out.count = 4; }
            else if (kOfxParamTypeInteger == type) { out.count = 1; out.kind = ParamShape::Int; }
            else if (kOfxParamTypeInteger2D == type) { out.count = 2; out.kind = ParamShape::Int; }
            else if (kOfxParamTypeInteger3D == type) { out.count = 3; out.kind = ParamShape::Int; }
            else if (kOfxParamTypeBoolean == type) { out.count = 1; out.kind = ParamShape::Int; }
            else if (kOfxParamTypeChoice == type) { out.count = 1; out.kind = ParamShape::Int; }
            else if (kOfxParamTypeString == type) { out.count = 1; out.kind = ParamShape::String; }
            else if (kOfxParamTypeCustom == type) { out.count = 1; out.kind = ParamShape::String; }
            else if ("OfxParamTypeStrChoice" == type) { out.count = 1; out.kind = ParamShape::String; }
            return out;
        }
    }

    namespace
    {
    OfxStatus getParamValue(OfxParamHandle handle, double time, va_list args)
    {
        // The plugin passes pointers of the declared type, so the value is
        // written by that type whatever the JSON or the default stored.
        const ImageEffectParam* param = (const ImageEffectParam*)handle;
        if (!param)
        {
            return kOfxStatErrBadHandle;
        }
        const ParamShape shape = getParamShape(param->type);
        if (0 == shape.count)
        {
            return kOfxStatErrUnsupported;
        }
        if (ParamShape::String == shape.kind)
        {
            // A pointer into the stored value: it stays valid while the
            // parameter does. Without a string the plugin gets an empty one
            // and an error.
            static char empty[] = "";
            char** out = va_arg(args, char**);
            const std::any& value = getParamStepValue(*param, time);
            if (value.type() != typeid(std::string))
            {
                *out = empty;
                return kOfxStatFailed;
            }
            *out = const_cast<char*>(std::any_cast<const std::string&>(value).c_str());
        }
        else
        {
            const std::vector<double> values = getParamDoubles(*param, time);
            for (int i = 0; i < shape.count; ++i)
            {
                const double value = i < values.size() ? values[i] : 0.0;
                if (ParamShape::Int == shape.kind)
                {
                    *va_arg(args, int*) = static_cast<int>(std::lround(value));
                }
                else
                {
                    *va_arg(args, double*) = value;
                }
            }
        }
        return kOfxStatOK;
    }

    // The derivative or the integral: doubles only.
    OfxStatus putParamDoubles(OfxParamHandle handle, const std::vector<double>& values, va_list args)
    {
        const ImageEffectParam* param = (const ImageEffectParam*)handle;
        const ParamShape shape = getParamShape(param->type);
        if (0 == shape.count || shape.kind != ParamShape::Double)
            return kOfxStatErrUnsupported;
        for (int i = 0; i < shape.count; ++i)
        {
            *va_arg(args, double*) = i < values.size() ? values[i] : 0.0;
        }
        return kOfxStatOK;
    }
    }

    OfxStatus ImageEffectHost::_paramGetValue(OfxParamHandle handle, ...)
    {
        va_list args;
        va_start(args, handle);
        const OfxStatus out = handle ?
            getParamValue(handle, ((const ImageEffectParam*)handle)->time, args) :
            kOfxStatErrBadHandle;
        va_end(args);
        return out;
    }

    OfxStatus ImageEffectHost::_paramGetValueAtTime(OfxParamHandle handle, OfxTime time, ...)
    {
        va_list args;
        va_start(args, time);
        const OfxStatus out = getParamValue(handle, time, args);
        va_end(args);
        return out;
    }

    OfxStatus ImageEffectHost::_clipDefine(OfxImageEffectHandle effectHandle, const char* name, OfxPropertySetHandle* propHandle)
    {
        ImageEffectHandle* handle = (ImageEffectHandle*)effectHandle;
        if (!handle || !name)
            return kOfxStatErrBadHandle;
        // A clip defined again in another context keeps what the plugin set.
        const auto i = handle->plugin->clipPropSets.try_emplace(name);
        if (i.second)
        {
            setClipDescriptorDefaults(i.first->second, name);
        }
        if (propHandle)
        {
            *propHandle = (OfxPropertySetHandle)&i.first->second;
        }
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_clipGetHandle(OfxImageEffectHandle effectHandle, const char* name, OfxImageClipHandle* clip, OfxPropertySetHandle* propHandle)
    {
        ImageEffectHandle* handle = (ImageEffectHandle*)effectHandle;
        if (!handle || !handle->instance || !name || !clip)
            return kOfxStatErrBadHandle;
        const auto i = handle->instance->clips.find(name);
        if (i == handle->instance->clips.end())
        {
            *clip = nullptr;
            return kOfxStatErrUnknown;
        }
        *clip = (OfxImageClipHandle)&i->second;
        if (propHandle)
        {
            *propHandle = (OfxPropertySetHandle)&i->second.props;
        }
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_clipGetPropertySet(OfxImageClipHandle handle, OfxPropertySetHandle* propHandle)
    {
        ImageEffectClip* clip = (ImageEffectClip*)handle;
        if (!clip || !propHandle)
            return kOfxStatErrBadHandle;
        *propHandle = (OfxPropertySetHandle)&clip->props;
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_clipGetImage(OfxImageClipHandle handle, OfxTime time, const OfxRectD*, OfxPropertySetHandle* propHandle)
    {
        ImageEffectClip* clip = (ImageEffectClip*)handle;
        if (!clip || !propHandle)
            return kOfxStatErrBadHandle;
        PropertySet* image = nullptr;
        const OfxStatus out = getClipImage(*clip, time, &image);
        *propHandle = (OfxPropertySetHandle)image;
        return out;
    }

    OfxStatus ImageEffectHost::_clipReleaseImage(OfxPropertySetHandle handle)
    {
        return releaseClipImage((const PropertySet*)handle);
    }

    OfxStatus ImageEffectHost::_clipGetRegionOfDefinition(OfxImageClipHandle handle, OfxTime, OfxRectD* bounds)
    {
        // The clip's region of definition is its image's.
        const ImageEffectClip* clip = (const ImageEffectClip*)handle;
        if (!clip || !bounds)
            return kOfxStatErrBadHandle;
        int i[4] = { 0, 0, 0, 0 };
        if (!clip->hasImage ||
            clip->image.getIntN(kOfxImagePropRegionOfDefinition, 4, i) != kOfxStatOK)
            return kOfxStatFailed;
        bounds->x1 = i[0];
        bounds->y1 = i[1];
        bounds->x2 = i[2];
        bounds->y2 = i[3];
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_memoryAlloc(void*, size_t nBytes, void** allocatedData)
    {
        if (!allocatedData)
            return kOfxStatErrBadHandle;
        *allocatedData = std::malloc(nBytes > 0 ? nBytes : 1);
        return *allocatedData ? kOfxStatOK : kOfxStatErrMemory;
    }

    OfxStatus ImageEffectHost::_memoryFree(void* allocatedData)
    {
        if (!allocatedData)
            return kOfxStatErrBadHandle;
        std::free(allocatedData);
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_multiThread(OfxThreadFunctionV1 func, unsigned int nThreads, void* customArg)
    {
        if (!func)
            return kOfxStatFailed;
        if (spawnedThread)
            return kOfxStatErrExists;
        if (0 == nThreads)
        {
            _multiThreadNumCPUs(&nThreads);
        }
        std::vector<std::thread> threads;
        try
        {
            for (unsigned int i = 0; i < nThreads; ++i)
            {
                threads.emplace_back([func, i, nThreads, customArg]
                    {
                        threadIndex = i;
                        spawnedThread = true;
                        func(i, nThreads, customArg);
                    });
            }
        }
        catch (const std::exception&)
        {
            for (auto& thread : threads)
            {
                thread.join();
            }
            return kOfxStatFailed;
        }
        for (auto& thread : threads)
        {
            thread.join();
        }
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_multiThreadNumCPUs(unsigned int* nCPUs)
    {
        if (!nCPUs)
            return kOfxStatFailed;
        *nCPUs = std::max(1U, std::thread::hardware_concurrency());
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_multiThreadIndex(unsigned int* index)
    {
        if (!index)
            return kOfxStatFailed;
        *index = threadIndex;
        return kOfxStatOK;
    }

    int ImageEffectHost::_multiThreadIsSpawnedThread()
    {
        return spawnedThread ? 1 : 0;
    }

    OfxStatus ImageEffectHost::_mutexCreate(OfxMutexHandle* mutex, int lockCount)
    {
        if (!mutex)
            return kOfxStatErrBadHandle;
        auto m = new std::recursive_mutex;
        for (int i = 0; i < lockCount; ++i)
        {
            m->lock();
        }
        *mutex = reinterpret_cast<OfxMutexHandle>(m);
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_mutexDestroy(const OfxMutexHandle mutex)
    {
        if (!mutex)
            return kOfxStatErrBadHandle;
        delete reinterpret_cast<std::recursive_mutex*>(mutex);
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_mutexLock(const OfxMutexHandle mutex)
    {
        if (!mutex)
            return kOfxStatErrBadHandle;
        reinterpret_cast<std::recursive_mutex*>(mutex)->lock();
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_mutexUnLock(const OfxMutexHandle mutex)
    {
        if (!mutex)
            return kOfxStatErrBadHandle;
        reinterpret_cast<std::recursive_mutex*>(mutex)->unlock();
        return kOfxStatOK;
    }

    OfxStatus ImageEffectHost::_mutexTryLock(const OfxMutexHandle mutex)
    {
        if (!mutex)
            return kOfxStatErrBadHandle;
        return reinterpret_cast<std::recursive_mutex*>(mutex)->try_lock() ? kOfxStatOK : kOfxStatFailed;
    }

    OfxStatus ImageEffectHost::_message(void* handle, const char* messageType, const char*, const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        const OfxStatus out = printMessage(handle, messageType, format, args);
        va_end(args);
        return out;
    }

    OfxStatus ImageEffectHost::_setPersistentMessage(void* handle, const char* messageType, const char*, const char* format, ...)
    {
        if (!handle)
            return kOfxStatErrBadHandle;
        va_list args;
        va_start(args, format);
        const OfxStatus out = printMessage(handle, messageType, format, args);
        va_end(args);
        return out;
    }
}
