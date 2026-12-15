// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#include "ImageEffect.h"

#include <toucanRender/Util.h>

#include <OpenFX/ofxParametricParam.h>

#include <OpenImageIO/imagebufalgo.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace toucan
{
    namespace
    {
        void setProjectSize(PropertySet& props, int width, int height)
        {
            const double size[] = { static_cast<double>(width), static_cast<double>(height) };
            const double offset[] = { 0.0, 0.0 };
            props.setDoubleN(kOfxImageEffectPropProjectSize, 2, size);
            props.setDoubleN(kOfxImageEffectPropProjectExtent, 2, size);
            props.setDoubleN(kOfxImageEffectPropProjectOffset, 2, offset);
        }

        // The pixel depths the host offers, shallowest first.
        const std::vector<std::string> hostDepths =
        {
            kOfxBitDepthByte,
            kOfxBitDepthShort,
            kOfxBitDepthHalf,
            kOfxBitDepthFloat
        };

        std::string getDepth(const OIIO::TypeDesc& format)
        {
            std::string out;
            if (OIIO::TypeDesc::UINT8 == format) out = kOfxBitDepthByte;
            else if (OIIO::TypeDesc::UINT16 == format) out = kOfxBitDepthShort;
            else if (OIIO::TypeDesc::HALF == format) out = kOfxBitDepthHalf;
            else if (OIIO::TypeDesc::FLOAT == format) out = kOfxBitDepthFloat;
            return out;
        }

        OIIO::TypeDesc getFormat(const std::string& depth)
        {
            OIIO::TypeDesc out = OIIO::TypeDesc::UNKNOWN;
            if (kOfxBitDepthByte == depth) out = OIIO::TypeDesc::UINT8;
            else if (kOfxBitDepthShort == depth) out = OIIO::TypeDesc::UINT16;
            else if (kOfxBitDepthHalf == depth) out = OIIO::TypeDesc::HALF;
            else if (kOfxBitDepthFloat == depth) out = OIIO::TypeDesc::FLOAT;
            return out;
        }

        // The components an image already has, or none if it has to be
        // converted: grey, or grey and alpha.
        std::string getComponents(const OIIO::ImageSpec& spec)
        {
            std::string out;
            switch (spec.nchannels)
            {
            case 1: if (0 == spec.alpha_channel) out = kOfxImageComponentAlpha; break;
            case 3: out = kOfxImageComponentRGB; break;
            case 4: out = kOfxImageComponentRGBA; break;
            default: break;
            }
            return out;
        }

        int getChannelCount(const std::string& components)
        {
            int out = 0;
            if (kOfxImageComponentAlpha == components) out = 1;
            else if (kOfxImageComponentRGB == components) out = 3;
            else if (kOfxImageComponentRGBA == components) out = 4;
            return out;
        }

        std::vector<std::string> getStrings(const PropertySet& props, const char* property)
        {
            std::vector<std::string> out;
            int count = 0;
            props.getDimension(property, &count);
            for (int i = 0; i < count; ++i)
            {
                char* value = nullptr;
                props.getString(property, i, &value);
                if (value)
                {
                    out.push_back(value);
                }
            }
            return out;
        }

        std::string getString(const PropertySet& props, const char* property)
        {
            char* value = nullptr;
            props.getString(property, 0, &value);
            return value ? value : std::string();
        }

        // An empty list supports anything.
        bool supports(const std::vector<std::string>& list, const std::string& value)
        {
            return !value.empty() &&
                (list.empty() || std::find(list.begin(), list.end(), value) != list.end());
        }

        // The depth for an image: its own if the plugin takes it, or the
        // deepest the plugin takes.
        std::string chooseDepth(const std::vector<std::string>& supported, const std::string& depth)
        {
            if (supports(supported, depth))
            {
                return depth;
            }
            for (auto i = hostDepths.rbegin(); i != hostDepths.rend(); ++i)
            {
                if (supports(supported, *i))
                {
                    return *i;
                }
            }
            return kOfxBitDepthFloat;
        }

        // The components for an image: its own if the clip takes them, or
        // the nearest the clip takes.
        std::string chooseComponents(const std::vector<std::string>& supported, const OIIO::ImageSpec& spec)
        {
            const std::string components = getComponents(spec);
            if (supports(supported, components))
            {
                return components;
            }
            const bool alpha = spec.alpha_channel >= 0 || 2 == spec.nchannels || spec.nchannels > 4;
            const std::vector<std::string> order = alpha ?
                std::vector<std::string>{ kOfxImageComponentRGBA, kOfxImageComponentRGB, kOfxImageComponentAlpha } :
                std::vector<std::string>{ kOfxImageComponentRGB, kOfxImageComponentRGBA, kOfxImageComponentAlpha };
            for (const auto& i : order)
            {
                if (supports(supported, i))
                {
                    return i;
                }
            }
            return order.front();
        }

        int depthRank(const std::string& depth)
        {
            const auto i = std::find(hostDepths.begin(), hostDepths.end(), depth);
            return i != hostDepths.end() ? static_cast<int>(i - hostDepths.begin()) : -1;
        }

        // Convert an image to the depth and components a clip asks for.
        OIIO::ImageBuf convertImage(
            const OIIO::ImageBuf& in,
            const std::string& depth,
            const std::string& components)
        {
            const auto& spec = in.spec();
            const int channels = getChannelCount(components);
            const OIIO::TypeDesc format = getFormat(depth);
            if ((0 == channels || channels == spec.nchannels) &&
                (OIIO::TypeDesc::UNKNOWN == format || format == spec.format))
            {
                return in;
            }
            OIIO::ImageBuf out = in;
            if (channels > 0 && (channels != spec.nchannels || getComponents(spec) != components))
            {
                // Where the colour and the alpha come from: colour, grey,
                // or nothing (white); alpha, or nothing (opaque).
                int alpha = spec.alpha_channel;
                if (alpha < 0 && (2 == spec.nchannels || spec.nchannels > 4))
                {
                    alpha = 2 == spec.nchannels ? 1 : 3;
                }
                const std::vector<int> colour = spec.nchannels >= 3 ?
                    std::vector<int>{ 0, 1, 2 } :
                    std::vector<int>{ 0, 0, 0 };
                std::vector<int> order;
                std::vector<float> values;
                if (channels >= 3)
                {
                    order = colour;
                    values = { 1.F, 1.F, 1.F };
                }
                if (4 == channels || 1 == channels)
                {
                    order.push_back(alpha);
                    values.push_back(1.F);
                }
                out = OIIO::ImageBufAlgo::channels(in, channels, order, values);
            }
            if (format != OIIO::TypeDesc::UNKNOWN && format != out.spec().format)
            {
                OIIO::ImageBuf tmp;
                tmp.copy(out, format);
                out = std::move(tmp);
            }
            return out;
        }

        // A clip's image, and its pixels as mapped and as they were.
        void setClipImage(
            ImageEffectClip& clip,
            const OIIO::ImageBuf& buf,
            const std::string& unmappedDepth,
            const std::string& unmappedComponents)
        {
            clip.image = bufToPropSet(buf);
            clip.hasImage = true;
            for (const char* property : {
                kOfxImageEffectPropPixelDepth,
                kOfxImageEffectPropComponents,
                kOfxImageEffectPropPreMultiplication })
            {
                clip.props.setString(property, 0, getString(clip.image, property).c_str());
            }
            clip.props.setString(kOfxImageClipPropUnmappedPixelDepth, 0, unmappedDepth.c_str());
            clip.props.setString(kOfxImageClipPropUnmappedComponents, 0, unmappedComponents.c_str());
        }

        std::vector<std::vector<std::pair<double, double> > > getCurves(const std::any& value)
        {
            std::vector<std::vector<std::pair<double, double> > > out;
            if (value.type() != typeid(OTIO_NS::AnyVector))
                return out;
            const auto& list = std::any_cast<const OTIO_NS::AnyVector&>(value);
            auto getPoint = [](const std::any& a, std::pair<double, double>& point)
            {
                if (a.type() != typeid(OTIO_NS::AnyVector))
                    return false;
                const auto& v = std::any_cast<const OTIO_NS::AnyVector&>(a);
                if (v.size() != 2)
                    return false;
                double d[2] = { 0.0, 0.0 };
                for (size_t i = 0; i < 2; ++i)
                {
                    if (v[i].type() == typeid(double)) d[i] = std::any_cast<double>(v[i]);
                    else if (v[i].type() == typeid(int64_t)) d[i] = static_cast<double>(std::any_cast<int64_t>(v[i]));
                    else if (v[i].type() == typeid(int)) d[i] = std::any_cast<int>(v[i]);
                    else return false;
                }
                point = { d[0], d[1] };
                return true;
            };
            auto getCurve = [&getPoint](const OTIO_NS::AnyVector& points)
            {
                std::vector<std::pair<double, double> > curve;
                for (const auto& p : points)
                {
                    std::pair<double, double> point;
                    if (getPoint(p, point))
                    {
                        curve.push_back(point);
                    }
                }
                std::sort(curve.begin(), curve.end());
                return curve;
            };
            std::pair<double, double> point;
            if (!list.empty() && getPoint(list[0], point))
            {
                out.push_back(getCurve(list));
            }
            else
            {
                for (const auto& i : list)
                {
                    if (i.type() == typeid(OTIO_NS::AnyVector))
                    {
                        out.push_back(getCurve(std::any_cast<const OTIO_NS::AnyVector&>(i)));
                    }
                }
            }
            return out;
        }

        OfxRectI getBounds(const OIIO::ImageBuf& buf)
        {
            return OfxRectI{ 0, 0, buf.spec().width, buf.spec().height };
        }
    }

    std::string getStatusName(OfxStatus status)
    {
        switch (status)
        {
        case kOfxStatOK: return "kOfxStatOK";
        case kOfxStatFailed: return "kOfxStatFailed";
        case kOfxStatErrFatal: return "kOfxStatErrFatal";
        case kOfxStatErrUnknown: return "kOfxStatErrUnknown";
        case kOfxStatErrMissingHostFeature: return "kOfxStatErrMissingHostFeature";
        case kOfxStatErrUnsupported: return "kOfxStatErrUnsupported";
        case kOfxStatErrExists: return "kOfxStatErrExists";
        case kOfxStatErrFormat: return "kOfxStatErrFormat";
        case kOfxStatErrMemory: return "kOfxStatErrMemory";
        case kOfxStatErrBadHandle: return "kOfxStatErrBadHandle";
        case kOfxStatErrBadIndex: return "kOfxStatErrBadIndex";
        case kOfxStatErrValue: return "kOfxStatErrValue";
        case kOfxStatReplyYes: return "kOfxStatReplyYes";
        case kOfxStatReplyNo: return "kOfxStatReplyNo";
        case kOfxStatReplyDefault: return "kOfxStatReplyDefault";
        default: break;
        }
        return std::to_string(status);
    }

    bool anyToDouble(const std::any& a, double& out)
    {
        if (a.type() == typeid(double)) out = std::any_cast<double>(a);
        else if (a.type() == typeid(float)) out = std::any_cast<float>(a);
        else if (a.type() == typeid(int64_t)) out = static_cast<double>(std::any_cast<int64_t>(a));
        else if (a.type() == typeid(int)) out = std::any_cast<int>(a);
        else if (a.type() == typeid(bool)) out = std::any_cast<bool>(a) ? 1.0 : 0.0;
        else return false;
        return true;
    }

    std::vector<double> anyToDoubles(const std::any& a)
    {
        std::vector<double> out;
        double d = 0.0;
        if (anyToDouble(a, d))
        {
            out.push_back(d);
        }
        else if (a.type() == typeid(OTIO_NS::AnyVector))
        {
            for (const auto& i : std::any_cast<const OTIO_NS::AnyVector&>(a))
            {
                out.push_back(anyToDouble(i, d) ? d : 0.0);
            }
        }
        return out;
    }

    double evaluateMonotoneCubic(const std::vector<std::pair<double, double> >& points, double x)
    {
        const size_t n = points.size();
        if (0 == n)
            return x;
        if (1 == n || x <= points.front().first)
            return points.front().second;
        if (x >= points.back().first)
            return points.back().second;

        // Secants, then tangents (Fritsch and Carlson).
        std::vector<double> h(n - 1);
        std::vector<double> delta(n - 1);
        for (size_t i = 0; i < n - 1; ++i)
        {
            h[i] = points[i + 1].first - points[i].first;
            delta[i] = h[i] > 0.0 ? (points[i + 1].second - points[i].second) / h[i] : 0.0;
        }
        std::vector<double> m(n);
        m[0] = delta[0];
        m[n - 1] = delta[n - 2];
        for (size_t i = 1; i < n - 1; ++i)
        {
            m[i] = delta[i - 1] * delta[i] <= 0.0 ? 0.0 : (delta[i - 1] + delta[i]) / 2.0;
        }
        for (size_t i = 0; i < n - 1; ++i)
        {
            if (0.0 == delta[i])
            {
                m[i] = 0.0;
                m[i + 1] = 0.0;
                continue;
            }
            const double a = m[i] / delta[i];
            const double b = m[i + 1] / delta[i];
            const double r = a * a + b * b;
            if (r > 9.0)
            {
                const double t = 3.0 / std::sqrt(r);
                m[i] = t * a * delta[i];
                m[i + 1] = t * b * delta[i];
            }
        }

        size_t i = 0;
        while (i < n - 2 && x > points[i + 1].first)
        {
            ++i;
        }
        if (h[i] <= 0.0)
            return points[i].second;
        const double t = (x - points[i].first) / h[i];
        const double t2 = t * t;
        const double t3 = t2 * t;
        return
            (2.0 * t3 - 3.0 * t2 + 1.0) * points[i].second +
            (t3 - 2.0 * t2 + t) * h[i] * m[i] +
            (-2.0 * t3 + 3.0 * t2) * points[i + 1].second +
            (t3 - t2) * h[i] * m[i + 1];
    }

    bool isParamStepped(const ImageEffectParam& param)
    {
        if ("step" == param.interpolation ||
            kOfxParamTypeBoolean == param.type ||
            kOfxParamTypeChoice == param.type ||
            kOfxParamTypeString == param.type ||
            kOfxParamTypeCustom == param.type ||
            "OfxParamTypeStrChoice" == param.type)
        {
            return true;
        }
        // Keys that are not numbers step too.
        for (const auto& key : param.keys)
        {
            if (anyToDoubles(key.second).empty())
            {
                return true;
            }
        }
        return false;
    }

    const std::any& getParamStepValue(const ImageEffectParam& param, double time)
    {
        if (param.keys.empty())
            return param.value;
        const std::any* out = &param.keys.front().second;
        for (const auto& key : param.keys)
        {
            if (key.first <= time)
            {
                out = &key.second;
            }
        }
        return *out;
    }

    std::vector<double> getParamDoubles(const ImageEffectParam& param, double time)
    {
        if (param.keys.empty() || isParamStepped(param))
            return anyToDoubles(getParamStepValue(param, time));

        // Each number moves on its own, through the keys that have it.
        std::vector<std::vector<double> > values;
        size_t count = 0;
        for (const auto& key : param.keys)
        {
            values.push_back(anyToDoubles(key.second));
            count = std::max(count, values.back().size());
        }
        std::vector<double> out(count, 0.0);
        for (size_t c = 0; c < count; ++c)
        {
            std::vector<std::pair<double, double> > points;
            for (size_t k = 0; k < param.keys.size(); ++k)
            {
                if (c < values[k].size())
                {
                    points.push_back({ param.keys[k].first, values[k][c] });
                }
            }
            if (points.empty())
                continue;
            if ("smooth" == param.interpolation)
            {
                out[c] = evaluateMonotoneCubic(points, time);
            }
            else if (time <= points.front().first)
            {
                out[c] = points.front().second;
            }
            else if (time >= points.back().first)
            {
                out[c] = points.back().second;
            }
            else
            {
                size_t i = 0;
                while (i < points.size() - 2 && time > points[i + 1].first)
                {
                    ++i;
                }
                const double span = points[i + 1].first - points[i].first;
                const double t = span > 0.0 ? (time - points[i].first) / span : 0.0;
                out[c] = points[i].second + (points[i + 1].second - points[i].second) * t;
            }
        }
        return out;
    }

    std::vector<double> getParamDerivative(const ImageEffectParam& param, double time)
    {
        std::vector<double> out = anyToDoubles(getParamStepValue(param, time));
        if (param.keys.size() < 2 || isParamStepped(param))
        {
            std::fill(out.begin(), out.end(), 0.0);
            return out;
        }
        const double h = 1e-4;
        const auto a = getParamDoubles(param, time - h);
        const auto b = getParamDoubles(param, time + h);
        out.resize(std::min(a.size(), b.size()));
        for (size_t i = 0; i < out.size(); ++i)
        {
            out[i] = (b[i] - a[i]) / (2.0 * h);
        }
        return out;
    }

    std::vector<double> getParamIntegral(const ImageEffectParam& param, double time1, double time2)
    {
        const double sign = time2 < time1 ? -1.0 : 1.0;
        if (time2 < time1)
        {
            std::swap(time1, time2);
        }

        // Between keys the value is constant, linear or cubic, so Simpson's
        // rule over each span is exact.
        std::vector<double> times = { time1 };
        for (const auto& key : param.keys)
        {
            if (key.first > time1 && key.first < time2)
            {
                times.push_back(key.first);
            }
        }
        times.push_back(time2);
        std::vector<double> out;
        const bool stepped = isParamStepped(param);
        for (size_t i = 0; i + 1 < times.size(); ++i)
        {
            const double a = times[i];
            const double b = times[i + 1];
            if (b <= a)
                continue;
            std::vector<double> fa, fm, fb;
            if (stepped)
            {
                // A step holds the value from the start of the span.
                fa = fm = fb = anyToDoubles(getParamStepValue(param, a));
            }
            else
            {
                fa = getParamDoubles(param, a);
                fm = getParamDoubles(param, (a + b) / 2.0);
                fb = getParamDoubles(param, b);
            }
            const size_t n = std::min({ fa.size(), fm.size(), fb.size() });
            out.resize(std::max(out.size(), n), 0.0);
            for (size_t c = 0; c < n; ++c)
            {
                out[c] += (b - a) / 6.0 * (fa[c] + 4.0 * fm[c] + fb[c]);
            }
        }
        for (auto& v : out)
        {
            v *= sign;
        }
        return out;
    }

    namespace
    {
        // Which clip an image at another time belongs to, for its release.
        std::mutex fetchedMutex;
        std::map<const PropertySet*, ImageEffectClip*> fetchedClips;
    }

    OfxStatus getClipImage(ImageEffectClip& clip, double time, PropertySet** out)
    {
        *out = nullptr;
        if (!clip.hasImage)
            return kOfxStatFailed;
        if (std::fabs(time - clip.time) < 1e-6)
        {
            *out = &clip.image;
            return kOfxStatOK;
        }
        if (!clip.fetch)
            return kOfxStatFailed;
        {
            std::lock_guard<std::mutex> lock(*clip.mutex);
            for (auto& i : clip.fetched)
            {
                if (std::fabs(i.time - time) < 1e-6)
                {
                    ++i.refs;
                    *out = &i.props;
                    return kOfxStatOK;
                }
            }
        }

        // Built and rendered without the lock: plugins may fetch from
        // several threads, and the input may fetch in turn.
        OIIO::ImageBuf buf = clip.fetch(time);
        if (buf.spec().width <= 0 || buf.spec().height <= 0)
            return kOfxStatFailed;

        std::lock_guard<std::mutex> lock(*clip.mutex);
        for (auto& i : clip.fetched)
        {
            if (std::fabs(i.time - time) < 1e-6)
            {
                ++i.refs;
                *out = &i.props;
                return kOfxStatOK;
            }
        }
        clip.fetched.push_back({ time, buf, PropertySet(), 1 });
        auto& fetched = clip.fetched.back();
        fetched.props = bufToPropSet(fetched.buf);
        {
            std::lock_guard<std::mutex> lock(fetchedMutex);
            fetchedClips[&fetched.props] = &clip;
        }
        *out = &fetched.props;
        return kOfxStatOK;
    }

    OfxStatus releaseClipImage(const PropertySet* image)
    {
        if (!image)
            return kOfxStatErrBadHandle;
        ImageEffectClip* clip = nullptr;
        {
            std::lock_guard<std::mutex> lock(fetchedMutex);
            const auto i = fetchedClips.find(image);
            if (i == fetchedClips.end())
            {
                // The image being rendered, which lasts the render.
                return kOfxStatOK;
            }
            clip = i->second;
        }
        std::lock_guard<std::mutex> lock(*clip->mutex);
        for (auto i = clip->fetched.begin(); i != clip->fetched.end(); ++i)
        {
            if (&i->props == image)
            {
                if (--i->refs <= 0)
                {
                    {
                        std::lock_guard<std::mutex> lock(fetchedMutex);
                        fetchedClips.erase(&i->props);
                    }
                    clip->fetched.erase(i);
                }
                break;
            }
        }
        return kOfxStatOK;
    }

    void clearClipImages(ImageEffectClip& clip)
    {
        std::lock_guard<std::mutex> lock(*clip.mutex);
        {
            std::lock_guard<std::mutex> lock(fetchedMutex);
            for (const auto& i : clip.fetched)
            {
                fetchedClips.erase(&i.props);
            }
        }
        clip.fetched.clear();
        clip.fetch = nullptr;
        clip.image = PropertySet();
        clip.hasImage = false;
    }

    namespace
    {
        // What changes from frame to frame: the time, and the range around
        // it.
        void applyFrame(ImageEffectInstance& instance, const ImageEffectInfo& info)
        {
            const double rate = info.time.rate() > 0.0 ? info.time.rate() : info.range.duration().rate();
            instance.time = info.time.value();
            instance.firstTime = info.time.value();
            instance.lastTime = info.time.value();
            if (info.range.duration().value() > 0.0)
            {
                instance.firstTime = info.range.start_time().value();
                instance.lastTime = info.range.end_time_inclusive().value();
            }
            for (auto& param : instance.params)
            {
                param.second.time = info.time.value();
            }
            auto& props = instance.propSet;
            props.setDouble(kOfxImageEffectPropFrameRate, 0, rate);
            props.setDouble(kOfxImageEffectInstancePropEffectDuration, 0, info.range.duration().value());
            if (info.projectSize.x > 0 && info.projectSize.y > 0)
            {
                setProjectSize(props, info.projectSize.x, info.projectSize.y);
            }
            const double frameRange[] = { instance.firstTime, instance.lastTime };
            for (auto& clip : instance.clips)
            {
                clip.second.props.setDouble(kOfxImageEffectPropFrameRate, 0, rate);
                clip.second.props.setDouble(kOfxImageEffectPropUnmappedFrameRate, 0, rate);
                clip.second.props.setDoubleN(kOfxImageEffectPropFrameRange, 2, frameRange);
                clip.second.props.setDoubleN(kOfxImageEffectPropUnmappedFrameRange, 2, frameRange);
            }
        }
    }

    ImageEffectInstance::ImageEffectInstance(
        const std::shared_ptr<ImageEffectHost>& host,
        ImageEffectPlugin& plugin) :
        host(host),
        plugin(&plugin),
        handle{ &plugin, this }
    {}

    ImageEffectInstance::~ImageEffectInstance()
    {
        if (created)
        {
            plugin->ofxPlugin->mainEntry(
                kOfxActionDestroyInstance,
                &handle,
                nullptr,
                nullptr);
        }
    }

    ImageEffectInstanceCache::ImageEffectInstanceCache()
    {}

    bool ImageEffectInstanceCache::Key::operator == (const Key& other) const
    {
        return owner == other.owner && plugin == other.plugin && inputCount == other.inputCount;
    }

    std::shared_ptr<ImageEffectInstance> ImageEffectInstanceCache::get(
        const void* owner,
        const ImageEffectPlugin* plugin,
        size_t inputCount)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const Key key{ owner, plugin, inputCount };
        for (auto i = _items.begin(); i != _items.end(); ++i)
        {
            if (i->first == key)
            {
                _items.splice(_items.begin(), _items, i);
                return _items.front().second;
            }
        }
        return nullptr;
    }

    void ImageEffectInstanceCache::add(
        const void* owner,
        const ImageEffectPlugin* plugin,
        size_t inputCount,
        const std::shared_ptr<ImageEffectInstance>& instance)
    {
        // The least recently used go first. A node still rendering with
        // one keeps it.
        std::lock_guard<std::mutex> lock(_mutex);
        _items.push_front({ Key{ owner, plugin, inputCount }, instance });
        while (_items.size() > 64)
        {
            _items.pop_back();
        }
    }

    std::shared_ptr<ImageEffectInstance> createImageEffectInstance(
        const std::shared_ptr<ImageEffectHost>& host,
        ImageEffectPlugin& plugin,
        const OTIO_NS::AnyDictionary& metaData,
        const std::vector<std::shared_ptr<IImageNode> >& inputs,
        const ImageEffectInfo& info)
    {
        auto out = std::make_shared<ImageEffectInstance>(host, plugin);
        ImageEffectInstance* _instance = out.get();
        ImageEffectPlugin& _plugin = plugin;
        std::string& _context = out->context;

        // Choose the context from the inputs: a plugin may support more than
        // one, and the first it lists may not be the one that fits.
        size_t inputCount = 0;
        for (const auto& input : inputs)
        {
            if (input)
            {
                ++inputCount;
            }
        }
        const auto supports = [&plugin](const char* context)
        {
            return std::find(plugin.contexts.begin(), plugin.contexts.end(), context) != plugin.contexts.end();
        };
        if (inputCount > 1 && supports(kOfxImageEffectContextTransition))
        {
            _context = kOfxImageEffectContextTransition;
        }
        else if (inputCount > 0 && supports(kOfxImageEffectContextFilter))
        {
            _context = kOfxImageEffectContextFilter;
        }
        else if (supports(kOfxImageEffectContextGenerator))
        {
            _context = kOfxImageEffectContextGenerator;
        }
        else if (!plugin.contexts.empty())
        {
            _context = plugin.contexts.front();
        }

        // The instance's properties.
        auto& props = _instance->propSet;
        props.setString(kOfxPropType, 0, kOfxTypeImageEffectInstance);
        props.setString(kOfxImageEffectPropContext, 0, _context.c_str());
        props.setPointer(kOfxPropInstanceData, 0, nullptr);
        setProjectSize(props, info.projectSize.x, info.projectSize.y);
        props.setDouble(kOfxImageEffectPropProjectPixelAspectRatio, 0, 1.0);
        props.setInt(kOfxImageEffectInstancePropSequentialRender, 0, 0);
        props.setInt(kOfxImageEffectPropSupportsTiles, 0, 0);
        props.setString(kOfxImageEffectPropOpenGLRenderSupported, 0, "false");
        props.setInt(kOfxPropIsInteractive, 0, 0);

        // The clips, with the inputs connected by the context's names.
        std::map<std::string, size_t> inputIndex;
        if (kOfxImageEffectContextFilter == _context)
        {
            inputIndex[kOfxImageEffectSimpleSourceClipName] = 0;
        }
        else if (kOfxImageEffectContextTransition == _context)
        {
            inputIndex[kOfxImageEffectTransitionSourceFromClipName] = 0;
            inputIndex[kOfxImageEffectTransitionSourceToClipName] = 1;
        }
        for (const auto& i : plugin.clipPropSets)
        {
            auto& clip = _instance->clips[i.first];
            clip.props = i.second;
            bool connected = kOfxImageEffectOutputClipName == i.first;
            const auto j = inputIndex.find(i.first);
            if (j != inputIndex.end())
            {
                connected = j->second < inputs.size() && inputs[j->second];
            }
            clip.props.setInt(kOfxImageClipPropConnected, 0, connected ? 1 : 0);
            for (const char* property : {
                kOfxImageEffectPropPixelDepth,
                kOfxImageClipPropUnmappedPixelDepth })
            {
                clip.props.setString(property, 0, kOfxBitDepthNone);
            }
            for (const char* property : {
                kOfxImageEffectPropComponents,
                kOfxImageClipPropUnmappedComponents })
            {
                clip.props.setString(property, 0, kOfxImageComponentNone);
            }
            clip.props.setString(kOfxImageEffectPropPreMultiplication, 0, kOfxImageUnPreMultiplied);
            clip.props.setDouble(kOfxImagePropPixelAspectRatio, 0, 1.0);
            clip.props.setString(kOfxImageClipPropFieldOrder, 0, kOfxImageFieldNone);
            clip.props.setInt(kOfxImageClipPropContinuousSamples, 0, 0);
        }

        // Set default values. They are stored the way OTIO metadata arrives,
        // a scalar or an AnyVector, so both take the same path in the host.
        for (const auto& param : _plugin.paramDefs)
        {
            // The definition, with a parametric parameter's default curves.
            auto& out = _instance->params[param.first];
            out = param.second;
            const PropertySet& def = param.second.props;
            int count = 0;
            def.getDimension(kOfxParamPropDefault, &count);
            auto props = def.getStringProperties();
            if (std::find(props.begin(), props.end(), kOfxParamPropDefault) != props.end())
            {
                char* s = nullptr;
                def.getString(kOfxParamPropDefault, 0, &s);
                if (s)
                {
                    out.value = std::string(s);
                }
                continue;
            }
            props = def.getDoubleProperties();
            if (std::find(props.begin(), props.end(), kOfxParamPropDefault) != props.end())
            {
                std::vector<double> d(count, 0.0);
                def.getDoubleN(kOfxParamPropDefault, count, d.data());
                // A spatial default the plugin gave as a fraction of the
                // project is converted to canonical coordinates.
                if (getString(def, kOfxParamPropDefaultCoordinateSystem) == kOfxParamCoordinatesNormalised &&
                    info.projectSize.x > 0 && info.projectSize.y > 0)
                {
                    const std::string doubleType = getString(def, kOfxParamPropDoubleType);
                    const double w = info.projectSize.x;
                    const double h = info.projectSize.y;
                    if ((kOfxParamDoubleTypeX == doubleType || kOfxParamDoubleTypeXAbsolute == doubleType) && count > 0)
                    {
                        d[0] *= w;
                    }
                    else if ((kOfxParamDoubleTypeY == doubleType || kOfxParamDoubleTypeYAbsolute == doubleType) && count > 0)
                    {
                        d[0] *= h;
                    }
                    else if ((kOfxParamDoubleTypeXY == doubleType || kOfxParamDoubleTypeXYAbsolute == doubleType) && count > 1)
                    {
                        d[0] *= w;
                        d[1] *= h;
                    }
                }
                if (1 == count)
                {
                    out.value = d[0];
                }
                else
                {
                    OTIO_NS::AnyVector v;
                    for (double i : d)
                    {
                        v.push_back(i);
                    }
                    out.value = v;
                }
                continue;
            }
            props = def.getIntProperties();
            if (std::find(props.begin(), props.end(), kOfxParamPropDefault) != props.end())
            {
                std::vector<int> n(count, 0);
                def.getIntN(kOfxParamPropDefault, count, n.data());
                if (1 == count)
                {
                    out.value = static_cast<int64_t>(n[0]);
                }
                else
                {
                    OTIO_NS::AnyVector v;
                    for (int i : n)
                    {
                        v.push_back(static_cast<int64_t>(i));
                    }
                    out.value = v;
                }
            }
        }

        // Set values. The "toucan" entry is toucan's own metadata.
        for (const auto& i : metaData)
        {
            if ("toucan" == i.first)
            {
                continue;
            }
            auto& out = _instance->params[i.first];
            const auto type = _plugin.paramTypes.find(i.first);
            if (type != _plugin.paramTypes.end())
            {
                out.type = type->second;
            }
            if (kOfxParamTypeParametric == out.type)
            {
                // Curves, each a list of points, each a key and a value; a
                // single curve may be given as just its points.
                out.curves = getCurves(i.second);
            }
            else
            {
                out.value = i.second;
            }
        }

        // Keyframes, from the toucan metadata:
        //
        //     "toucan": { "keyframes": { "name": {
        //         "interpolation": "linear",
        //         "keys": [[time, value], ...] } } }
        //
        // A parameter that does not animate takes its value at each frame,
        // and has no keys.
        const auto toucanData = metaData.find("toucan");
        if (toucanData != metaData.end() && toucanData->second.type() == typeid(OTIO_NS::AnyDictionary))
        {
            const auto& dict = std::any_cast<const OTIO_NS::AnyDictionary&>(toucanData->second);
            const auto keyframes = dict.find("keyframes");
            if (keyframes != dict.end() && keyframes->second.type() == typeid(OTIO_NS::AnyDictionary))
            {
                for (const auto& i : std::any_cast<const OTIO_NS::AnyDictionary&>(keyframes->second))
                {
                    const auto param = _instance->params.find(i.first);
                    if (param == _instance->params.end() ||
                        kOfxParamTypeParametric == param->second.type ||
                        i.second.type() != typeid(OTIO_NS::AnyDictionary))
                    {
                        continue;
                    }
                    auto& out = param->second;
                    const auto& spec = std::any_cast<const OTIO_NS::AnyDictionary&>(i.second);
                    const auto interpolation = spec.find("interpolation");
                    if (interpolation != spec.end() && interpolation->second.type() == typeid(std::string))
                    {
                        out.interpolation = std::any_cast<const std::string&>(interpolation->second);
                    }
                    const auto keys = spec.find("keys");
                    if (keys != spec.end() && keys->second.type() == typeid(OTIO_NS::AnyVector))
                    {
                        for (const auto& key : std::any_cast<const OTIO_NS::AnyVector&>(keys->second))
                        {
                            double time = 0.0;
                            if (key.type() == typeid(OTIO_NS::AnyVector))
                            {
                                const auto& pair = std::any_cast<const OTIO_NS::AnyVector&>(key);
                                if (2 == pair.size() && anyToDouble(pair[0], time))
                                {
                                    out.keys.push_back({ time, pair[1] });
                                }
                            }
                        }
                        std::stable_sort(out.keys.begin(), out.keys.end(),
                            [](const std::pair<double, std::any>& a, const std::pair<double, std::any>& b)
                            {
                                return a.first < b.first;
                            });
                    }
                    int animates = 1;
                    out.props.getInt(kOfxParamPropAnimates, 0, &animates);
                    out.animates = animates != 0;
                }
            }
        }
        applyFrame(*out, info);

        // Create the plugin instance.
        const OfxStatus ofxStatus = _plugin.ofxPlugin->mainEntry(
            kOfxActionCreateInstance,
            &out->handle,
            nullptr,
            nullptr);
        out->created = kOfxStatOK == ofxStatus || kOfxStatReplyDefault == ofxStatus;
        if (!out->created && _plugin.logError)
        {
            _plugin.logError("Cannot create an instance: " + getStatusName(ofxStatus) +
                "; the effect is skipped");
        }
        return out;
    }

    ImageEffectNode::ImageEffectNode(
        ImageEffectPlugin& plugin,
        const std::shared_ptr<ImageEffectInstance>& instance,
        const OTIO_NS::AnyDictionary& metaData,
        const std::string& name,
        const std::vector<std::shared_ptr<IImageNode> >& inputs,
        const ImageEffectInfo& info) :
        IImageNode(name, inputs),
        _plugin(plugin),
        _instance(instance),
        _metaData(metaData),
        _info(info)
    {
        _time = info.time;
    }

    ImageEffectNode::~ImageEffectNode()
    {}

    OIIO::ImageBuf ImageEffectNode::exec()
    {
        OIIO::ImageBuf out;

        // The inputs, by the clip names of the context.
        std::vector<std::pair<std::string, OIIO::ImageBuf> > inputs;
        IMATH_NAMESPACE::V2i size = IMATH_NAMESPACE::V2i(0, 0);
        auto i = _metaData.find("size");
        if (i != _metaData.end() && i->second.has_value())
        {
            anyToVec(std::any_cast<OTIO_NS::AnyVector>(i->second), size);
        }
        const std::string& context = _instance->context;
        if (context == kOfxImageEffectContextGenerator)
        {
            if (0 == size.x || 0 == size.y)
            {
                size = _info.projectSize;
            }
        }
        else if (
            context == kOfxImageEffectContextFilter &&
            !_inputs.empty() &&
            _inputs[0])
        {
            inputs.push_back({ kOfxImageEffectSimpleSourceClipName, _inputs[0]->exec() });
        }
        else if (
            context == kOfxImageEffectContextTransition &&
            _inputs.size() > 1 &&
            _inputs[0] &&
            _inputs[1])
        {
            inputs.push_back({ kOfxImageEffectTransitionSourceFromClipName, _inputs[0]->exec() });
            inputs.push_back({ kOfxImageEffectTransitionSourceToClipName, _inputs[1]->exec() });
        }
        else
        {
            return out;
        }

        // An effect whose instance could not be created is skipped.
        if (!_instance->created)
        {
            return !inputs.empty() ? inputs[0].second : out;
        }

        // The instance renders one frame at a time: other frames may be
        // asked for from other threads.
        std::lock_guard<std::mutex> instanceLock(_instance->mutex);
        applyFrame(*_instance, _info);

        // The output, the size of the first input unless the metadata says.
        OIIO::ImageSpec spec;
        if (!inputs.empty())
        {
            spec = inputs[0].second.spec();
            if (size.x > 0 && size.y > 0)
            {
                spec.width = size.x;
                spec.height = size.y;
            }
        }
        else
        {
            spec = OIIO::ImageSpec(size.x, size.y, 4);
        }
        if (spec.width <= 0 || spec.height <= 0)
        {
            return out;
        }
        auto outputClip = _instance->clips.find(kOfxImageEffectOutputClipName);
        if (outputClip == _instance->clips.end())
        {
            return out;
        }

        // A plugin that reads other frames: keep its inputs at this frame,
        // for the frames after it.
        int temporal = 0;
        _plugin.propSet.getInt(kOfxImageEffectPropTemporalClipAccess, 0, &temporal);
        if (temporal)
        {
            for (size_t i = 0; i < inputs.size() && i < _info.inputsCache.size(); ++i)
            {
                if (_info.inputsCache[i])
                {
                    _info.inputsCache[i](_time, inputs[i].second);
                }
            }
        }

        // Clip preferences. The defaults keep each image as it is where the
        // plugin takes it, and the output like the first input.
        const auto supportedDepths = getStrings(_plugin.propSet, kOfxImageEffectPropSupportedPixelDepths);
        int multipleDepths = 0;
        _plugin.propSet.getInt(kOfxImageEffectPropSupportsMultipleClipDepths, 0, &multipleDepths);
        struct ClipFormat
        {
            std::string depth;
            std::string components;
            std::string unmappedDepth;
            std::string unmappedComponents;
        };
        std::map<std::string, ClipFormat> formats;
        for (const auto& input : inputs)
        {
            const auto clip = _instance->clips.find(input.first);
            const auto supportedComponents = clip != _instance->clips.end() ?
                getStrings(clip->second.props, kOfxImageEffectPropSupportedComponents) :
                std::vector<std::string>();
            const auto& inputSpec = input.second.spec();
            ClipFormat format;
            format.unmappedDepth = getDepth(inputSpec.format);
            format.unmappedComponents = getComponents(inputSpec);
            format.depth = chooseDepth(supportedDepths, format.unmappedDepth);
            format.components = chooseComponents(supportedComponents, inputSpec);
            formats[input.first] = format;
        }
        {
            const auto supportedComponents =
                getStrings(outputClip->second.props, kOfxImageEffectPropSupportedComponents);
            ClipFormat format;
            if (!inputs.empty())
            {
                const auto& first = formats[inputs[0].first];
                format.depth = first.depth;
                OIIO::ImageSpec firstSpec = inputs[0].second.spec();
                firstSpec.nchannels = getChannelCount(first.components);
                firstSpec.alpha_channel = 4 == firstSpec.nchannels ? 3 : (1 == firstSpec.nchannels ? 0 : -1);
                format.components = chooseComponents(supportedComponents, firstSpec);
            }
            else
            {
                format.depth = chooseDepth(supportedDepths, kOfxBitDepthByte);
                format.components = chooseComponents(supportedComponents, spec);
            }
            format.unmappedDepth = format.depth;
            format.unmappedComponents = format.components;
            formats[kOfxImageEffectOutputClipName] = format;
        }
        if (!multipleDepths)
        {
            // One depth for every clip: the deepest.
            std::string depth;
            for (const auto& format : formats)
            {
                if (depthRank(format.second.depth) > depthRank(depth))
                {
                    depth = format.second.depth;
                }
            }
            for (auto& format : formats)
            {
                format.second.depth = depth;
            }
        }
        std::string outputPremult = kOfxImageUnPreMultiplied;
        if (kOfxImageComponentRGBA != formats[kOfxImageEffectOutputClipName].components)
        {
            outputPremult = kOfxImageOpaque;
        }
        {
            PropertySet outArgs;
            for (const auto& format : formats)
            {
                outArgs.setString(("OfxImageClipPropComponents_" + format.first).c_str(), 0, format.second.components.c_str());
                outArgs.setString(("OfxImageClipPropDepth_" + format.first).c_str(), 0, format.second.depth.c_str());
                outArgs.setDouble(("OfxImageClipPropPAR_" + format.first).c_str(), 0, 1.0);
            }
            const double rate = _info.time.rate() > 0.0 ? _info.time.rate() : 24.0;
            outArgs.setDouble(kOfxImageEffectPropFrameRate, 0, rate);
            outArgs.setString(kOfxImageClipPropFieldOrder, 0, kOfxImageFieldNone);
            outArgs.setString(kOfxImageEffectPropPreMultiplication, 0, outputPremult.c_str());
            outArgs.setInt(kOfxImageClipPropContinuousSamples, 0, 0);
            outArgs.setInt(kOfxImageEffectFrameVarying, 0, 0);
            const OfxStatus status = _plugin.ofxPlugin->mainEntry(
                kOfxImageEffectActionGetClipPreferences,
                &_instance->handle,
                nullptr,
                (OfxPropertySetHandle)&outArgs);
            if (kOfxStatOK == status)
            {
                for (auto& format : formats)
                {
                    const std::string depth = getString(outArgs, ("OfxImageClipPropDepth_" + format.first).c_str());
                    const std::string components = getString(outArgs, ("OfxImageClipPropComponents_" + format.first).c_str());
                    if (getFormat(depth) != OIIO::TypeDesc::UNKNOWN)
                    {
                        format.second.depth = depth;
                    }
                    if (getChannelCount(components) > 0)
                    {
                        format.second.components = components;
                    }
                }
                const std::string premult = getString(outArgs, kOfxImageEffectPropPreMultiplication);
                if (!premult.empty())
                {
                    outputPremult = premult;
                }
            }
        }

        // Give the plugin the images it asked for.
        std::vector<std::pair<std::string, OIIO::ImageBuf> > mapped;
        for (const auto& input : inputs)
        {
            const auto& format = formats[input.first];
            mapped.push_back({ input.first, convertImage(input.second, format.depth, format.components) });
        }
        {
            const auto& format = formats[kOfxImageEffectOutputClipName];
            const OIIO::TypeDesc outFormat = getFormat(format.depth);
            const int channels = getChannelCount(format.components);
            if (spec.format != outFormat || spec.nchannels != channels)
            {
                spec.set_format(outFormat);
                spec.nchannels = channels;
                spec.channelnames.clear();
                spec.default_channel_names();
                spec.alpha_channel = 4 == channels ? 3 : (1 == channels ? 0 : -1);
            }
            out = OIIO::ImageBuf(spec);
        }
        const double rate = _info.time.rate() > 0.0 ? _info.time.rate() : 24.0;
        for (size_t i = 0; i < mapped.size(); ++i)
        {
            const auto clip = _instance->clips.find(mapped[i].first);
            if (clip != _instance->clips.end())
            {
                const auto& format = formats[mapped[i].first];
                setClipImage(clip->second, mapped[i].second, format.unmappedDepth, format.unmappedComponents);
                clip->second.time = _time.value();

                // The input at another time, converted the same way.
                if (i < _info.inputsAt.size() && _info.inputsAt[i])
                {
                    const ImageNodeAt at = _info.inputsAt[i];
                    const auto cacheAt = i < _info.inputsCache.size() ?
                        _info.inputsCache[i] :
                        std::function<void(const OTIO_NS::RationalTime&, const OIIO::ImageBuf&)>();
                    const std::string depth = format.depth;
                    const std::string components = format.components;
                    clip->second.fetch = [at, cacheAt, depth, components, rate](double time)
                    {
                        OIIO::ImageBuf out;
                        const OTIO_NS::RationalTime t(time, rate);
                        if (auto node = at(t))
                        {
                            out = node->exec();
                            if (out.spec().width > 0 && out.spec().height > 0)
                            {
                                if (cacheAt)
                                {
                                    cacheAt(t, out);
                                }
                                out = convertImage(out, depth, components);
                            }
                        }
                        return out;
                    };
                }
            }
        }
        {
            const auto& format = formats[kOfxImageEffectOutputClipName];
            setClipImage(outputClip->second, out, format.depth, format.components);
            outputClip->second.time = _time.value();
            outputClip->second.image.setString(kOfxImageEffectPropPreMultiplication, 0, outputPremult.c_str());
            outputClip->second.props.setString(kOfxImageEffectPropPreMultiplication, 0, outputPremult.c_str());
        }
        if (0 == _info.projectSize.x || 0 == _info.projectSize.y)
        {
            setProjectSize(_instance->propSet, spec.width, spec.height);
        }
        const double renderScale[] = { 1.0, 1.0 };

        // The region of definition. By default: a generator's is the
        // project, a filter's its source, and a transition's both sources.
        const OfxRectI outBounds = getBounds(out);
        OfxRectD rod = { 0.0, 0.0, static_cast<double>(outBounds.x2), static_cast<double>(outBounds.y2) };
        if (kOfxImageEffectContextGenerator == context)
        {
            double projectSize[2] = { 0.0, 0.0 };
            _instance->propSet.getDoubleN(kOfxImageEffectPropProjectSize, 2, projectSize);
            rod = { 0.0, 0.0, projectSize[0], projectSize[1] };
        }
        else if (!mapped.empty())
        {
            rod = { 0.0, 0.0, 0.0, 0.0 };
            for (const auto& input : mapped)
            {
                rod.x2 = std::max(rod.x2, static_cast<double>(input.second.spec().width));
                rod.y2 = std::max(rod.y2, static_cast<double>(input.second.spec().height));
            }
        }
        {
            PropertySet inArgs;
            inArgs.setDouble(kOfxPropTime, 0, _time.value());
            inArgs.setDoubleN(kOfxImageEffectPropRenderScale, 2, renderScale);
            PropertySet outArgs;
            outArgs.setDoubleN(kOfxImageEffectPropRegionOfDefinition, 4, &rod.x1);
            if (kOfxStatOK == _plugin.ofxPlugin->mainEntry(
                kOfxImageEffectActionGetRegionOfDefinition,
                &_instance->handle,
                (OfxPropertySetHandle)&inArgs,
                (OfxPropertySetHandle)&outArgs))
            {
                outArgs.getDoubleN(kOfxImageEffectPropRegionOfDefinition, 4, &rod.x1);
            }
        }
        const int rodI[] =
        {
            static_cast<int>(std::floor(rod.x1)),
            static_cast<int>(std::floor(rod.y1)),
            static_cast<int>(std::ceil(rod.x2)),
            static_cast<int>(std::ceil(rod.y2))
        };
        outputClip->second.image.setIntN(kOfxImagePropRegionOfDefinition, 4, rodI);

        // Render only what is inside both the image and the region of
        // definition; the rest of the image stays clear.
        OfxRectI renderWindow;
        renderWindow.x1 = std::max(outBounds.x1, rodI[0]);
        renderWindow.y1 = std::max(outBounds.y1, rodI[1]);
        renderWindow.x2 = std::min(outBounds.x2, rodI[2]);
        renderWindow.y2 = std::min(outBounds.y2, rodI[3]);

        // An identity passes an input through.
        bool identity = false;
        {
            PropertySet inArgs;
            inArgs.setDouble(kOfxPropTime, 0, _time.value());
            inArgs.setString(kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
            inArgs.setIntN(kOfxImageEffectPropRenderWindow, 4, &renderWindow.x1);
            inArgs.setDoubleN(kOfxImageEffectPropRenderScale, 2, renderScale);
            PropertySet outArgs;
            outArgs.setString(kOfxPropName, 0, "");
            outArgs.setDouble(kOfxPropTime, 0, _time.value());
            if (kOfxStatOK == _plugin.ofxPlugin->mainEntry(
                kOfxImageEffectActionIsIdentity,
                &_instance->handle,
                (OfxPropertySetHandle)&inArgs,
                (OfxPropertySetHandle)&outArgs))
            {
                const std::string name = getString(outArgs, kOfxPropName);
                for (const auto& input : inputs)
                {
                    if (input.first == name)
                    {
                        out = input.second;
                        identity = true;
                        break;
                    }
                }
            }
        }

        if (!identity && renderWindow.x2 > renderWindow.x1 && renderWindow.y2 > renderWindow.y1)
        {
            PropertySet sequenceArgs;
            const double frameRange[] = { _time.value(), _time.value() };
            sequenceArgs.setDoubleN(kOfxImageEffectPropFrameRange, 2, frameRange);
            sequenceArgs.setDouble(kOfxImageEffectPropFrameStep, 0, 1.0);
            sequenceArgs.setInt(kOfxPropIsInteractive, 0, 0);
            sequenceArgs.setDoubleN(kOfxImageEffectPropRenderScale, 2, renderScale);
            sequenceArgs.setInt(kOfxImageEffectPropSequentialRenderStatus, 0, 0);
            sequenceArgs.setInt(kOfxImageEffectPropInteractiveRenderStatus, 0, 0);

            PropertySet args;
            args.setDouble(kOfxPropTime, 0, _time.value());
            args.setIntN(kOfxImageEffectPropRenderWindow, 4, &renderWindow.x1);
            args.setDoubleN(kOfxImageEffectPropRenderScale, 2, renderScale);
            args.setString(kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
            args.setInt(kOfxImageEffectPropSequentialRenderStatus, 0, 0);
            args.setInt(kOfxImageEffectPropInteractiveRenderStatus, 0, 0);
            args.setInt(kOfxImageEffectPropRenderQualityDraft, 0, 0);

            // A plugin whose render is not thread safe renders one instance
            // at a time.
            const std::string safety = getString(_plugin.propSet, kOfxImageEffectPluginRenderThreadSafety);
            std::unique_lock<std::mutex> lock(*_plugin.renderMutex, std::defer_lock);
            if (kOfxImageEffectRenderUnsafe == safety)
            {
                lock.lock();
            }
            _plugin.ofxPlugin->mainEntry(
                kOfxImageEffectActionBeginSequenceRender,
                &_instance->handle,
                (OfxPropertySetHandle)&sequenceArgs,
                nullptr);
            // A plugin that is fully thread safe and leaves the threading to
            // the host renders in strips, one for each thread.
            int hostFrameThreading = 1;
            _plugin.propSet.getInt(kOfxImageEffectPluginPropHostFrameThreading, 0, &hostFrameThreading);
            const int height = renderWindow.y2 - renderWindow.y1;
            int strips = 1;
            if (kOfxImageEffectRenderFullySafe == safety && hostFrameThreading)
            {
                const int minHeight = 16;
                strips = std::max(1, std::min(
                    static_cast<int>(std::max(1U, std::thread::hardware_concurrency())),
                    height / minHeight));
            }
            OfxStatus renderStatus = kOfxStatOK;
            if (strips <= 1)
            {
                renderStatus = _plugin.ofxPlugin->mainEntry(
                    kOfxImageEffectActionRender,
                    &_instance->handle,
                    (OfxPropertySetHandle)&args,
                    nullptr);
            }
            else
            {
                std::vector<PropertySet> stripArgs(strips, args);
                std::vector<OfxStatus> statuses(strips, kOfxStatOK);
                std::vector<std::thread> threads;
                for (int i = 0; i < strips; ++i)
                {
                    OfxRectI window = renderWindow;
                    window.y1 = renderWindow.y1 + height * i / strips;
                    window.y2 = renderWindow.y1 + height * (i + 1) / strips;
                    stripArgs[i].setIntN(kOfxImageEffectPropRenderWindow, 4, &window.x1);
                    threads.emplace_back([this, &stripArgs, &statuses, i]
                    {
                        statuses[i] = _plugin.ofxPlugin->mainEntry(
                            kOfxImageEffectActionRender,
                            &_instance->handle,
                            (OfxPropertySetHandle)&stripArgs[i],
                            nullptr);
                    });
                }
                for (auto& thread : threads)
                {
                    thread.join();
                }
                for (const auto status : statuses)
                {
                    if (status != kOfxStatOK)
                    {
                        renderStatus = status;
                        break;
                    }
                }
            }
            _plugin.ofxPlugin->mainEntry(
                kOfxImageEffectActionEndSequenceRender,
                &_instance->handle,
                (OfxPropertySetHandle)&sequenceArgs,
                nullptr);

            if (renderStatus != kOfxStatOK)
            {
                // A failed render is skipped.
                if (_plugin.logError)
                {
                    _plugin.logError("Render failed: " + getStatusName(renderStatus) +
                        "; the effect is skipped");
                }
                out = !inputs.empty() ? inputs[0].second : OIIO::ImageBuf();
            }
            else if (kOfxImagePreMultiplied == outputPremult && 4 == out.spec().nchannels)
            {
                // The graph's images are not premultiplied.
                OIIO::ImageBufAlgo::unpremult(out, out);
            }
        }

        // The images are only valid while the plugin renders.
        for (auto& clip : _instance->clips)
        {
            clearClipImages(clip.second);
        }

        return out;
    }
}
