// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#include "PropertySet.h"

#include <OpenFX/ofxImageEffect.h>

namespace toucan
{
    OfxStatus PropertySet::setPointer(const char* property, int index, void* value)
    {
        auto& v = _p[property];
        if (index >= v.size())
        {
            v.resize(index + 1);
        }
        v[index] = value;
        return kOfxStatOK;
    }

    OfxStatus PropertySet::setString(const char* property, int index, const char* value)
    {
        auto& v = _s[property];
        if (index >= v.size())
        {
            v.resize(index + 1);
        }
        v[index] = value;
        return kOfxStatOK;
    }

    OfxStatus PropertySet::setDouble(const char* property, int index, double value)
    {
        auto& v = _d[property];
        if (index >= v.size())
        {
            v.resize(index + 1);
        }
        v[index] = value;
        return kOfxStatOK;
    }

    OfxStatus PropertySet::setInt(const char* property, int index, int value)
    {
        auto& v = _i[property];
        if (index >= v.size())
        {
            v.resize(index + 1);
        }
        v[index] = value;
        return kOfxStatOK;
    }

    OfxStatus PropertySet::setPointerN(const char* property, int count, void* const* value)
    {
        auto& v = _p[property];
        v.resize(count);
        for (int i = 0; i < count; ++i)
        {
            v[i] = value[i];
        }
        return kOfxStatOK;
    }

    OfxStatus PropertySet::setStringN(const char* property, int count, const char* const* value)
    {
        auto& v = _s[property];
        v.resize(count);
        for (int i = 0; i < count; ++i)
        {
            v[i] = value[i];
        }
        return kOfxStatOK;
    }

    OfxStatus PropertySet::setDoubleN(const char* property, int count, const double* value)
    {
        auto& v = _d[property];
        v.resize(count);
        for (int i = 0; i < count; ++i)
        {
            v[i] = value[i];
        }
        return kOfxStatOK;
    }

    OfxStatus PropertySet::setIntN(const char* property, int count, const int* value)
    {
        auto& v = _i[property];
        v.resize(count);
        for (int i = 0; i < count; ++i)
        {
            v[i] = value[i];
        }
        return kOfxStatOK;
    }

    OfxStatus PropertySet::getPointer(const char* property, int index, void** value) const
    {
        auto p = _p.find(property);
        if (p != _p.end())
        {
            const auto& v = p->second;
            if (index < v.size())
            {
                *value = v[index];
                return kOfxStatOK;
            }
            return kOfxStatErrBadIndex;
        }
        return _notFound(property);
    }

    OfxStatus PropertySet::getString(const char* property, int index, char** value) const
    {
        auto s = _s.find(property);
        if (s != _s.end())
        {
            const auto& v = s->second;
            if (index < v.size())
            {
                // The stored string is handed out as is. It stays put until
                // the property is set again, and the plugin's own set is
                // only written at describe time, so the pointer is good for
                // the render it was asked in -- and one exec on each of two
                // threads can read it at once, which a scratch buffer here
                // could not allow.
                *value = const_cast<char*>(v[index].c_str());
                return kOfxStatOK;
            }
            return kOfxStatErrBadIndex;
        }
        return _notFound(property);
    }

    OfxStatus PropertySet::getDouble(const char* property, int index, double* value) const
    {
        auto d = _d.find(property);
        if (d != _d.end())
        {
            const auto& v = d->second;
            if (index < v.size())
            {
                *value = v[index];
                return kOfxStatOK;
            }
            return kOfxStatErrBadIndex;
        }
        return _notFound(property);
    }

    OfxStatus PropertySet::getInt(const char* property, int index, int* value) const
    {
        auto i = _i.find(property);
        if (i != _i.end())
        {
            const auto& v = i->second;
            if (index < v.size())
            {
                *value = v[index];
                return kOfxStatOK;
            }
            return kOfxStatErrBadIndex;
        }
        return _notFound(property);
    }

    OfxStatus PropertySet::getPointerN(const char* property, int count, void** value) const
    {
        auto p = _p.find(property);
        if (p != _p.end())
        {
            const auto& v = p->second;
            if (count == v.size())
            {
                for (int i = 0; i < count; ++i)
                {
                    value[i] = v[i];
                }
                return kOfxStatOK;
            }
            return kOfxStatErrBadIndex;
        }
        return _notFound(property);
    }

    OfxStatus PropertySet::getStringN(const char* property, int count, char** value) const
    {
        auto s = _s.find(property);
        if (s != _s.end())
        {
            const auto& v = s->second;
            if (count == v.size())
            {
                for (int i = 0; i < count; ++i)
                {
                    value[i] = const_cast<char*>(v[i].c_str());
                }
                return kOfxStatOK;
            }
            return kOfxStatErrBadIndex;
        }
        return _notFound(property);
    }

    OfxStatus PropertySet::getDoubleN(const char* property, int count, double* value) const
    {
        auto d = _d.find(property);
        if (d != _d.end())
        {
            const auto& v = d->second;
            if (count == v.size())
            {
                for (int i = 0; i < count; ++i)
                {
                    value[i] = v[i];
                }
                return kOfxStatOK;
            }
            return kOfxStatErrBadIndex;
        }
        return _notFound(property);
    }

    OfxStatus PropertySet::getIntN(const char* property, int count, int* value) const
    {
        auto i = _i.find(property);
        if (i != _i.end())
        {
            const auto& v = i->second;
            if (count == v.size())
            {
                for (int i = 0; i < count; ++i)
                {
                    value[i] = v[i];
                }
                return kOfxStatOK;
            }
            return kOfxStatErrBadIndex;
        }
        return _notFound(property);
    }

    OfxStatus PropertySet::reset(const char* property)
    {
        OfxStatus out = kOfxStatErrUnknown;
        auto p = _p.find(property);
        if (p != _p.end())
        {
            _p.erase(p);
            out = kOfxStatOK;
        }
        auto s = _s.find(property);
        if (s != _s.end())
        {
            _s.erase(s);
            out = kOfxStatOK;
        }
        auto d = _d.find(property);
        if (d != _d.end())
        {
            _d.erase(d);
            out = kOfxStatOK;
        }
        auto i = _i.find(property);
        if (i != _i.end())
        {
            _i.erase(i);
            out = kOfxStatOK;
        }
        return out;
    }

    OfxStatus PropertySet::getDimension(const char* property, int* count) const
    {
        OfxStatus out = kOfxStatErrUnknown;
        auto p = _p.find(property);
        if (p != _p.end())
        {
            *count = p->second.size();
            out = kOfxStatOK;
        }
        auto s = _s.find(property);
        if (s != _s.end())
        {
            *count = s->second.size();
            out = kOfxStatOK;
        }
        auto d = _d.find(property);
        if (d != _d.end())
        {
            *count = d->second.size();
            out = kOfxStatOK;
        }
        auto i = _i.find(property);
        if (i != _i.end())
        {
            *count = i->second.size();
            out = kOfxStatOK;
        }
        return out;
    }

    OfxStatus PropertySet::_notFound(const char* property) const
    {
        // A property stored with another type is the wrong type, not missing.
        return _p.count(property) || _s.count(property) || _d.count(property) || _i.count(property) ?
            kOfxStatErrValue :
            kOfxStatErrUnknown;
    }

    std::vector<std::string> PropertySet::getPointerProperties() const
    {
        std::vector<std::string> out;
        for (const auto& p : _p)
        {
            out.push_back(p.first);
        }
        return out;
    }

    std::vector<std::string> PropertySet::getStringProperties() const
    {
        std::vector<std::string> out;
        for (const auto& s : _s)
        {
            out.push_back(s.first);
        }
        return out;
    }

    std::vector<std::string> PropertySet::getDoubleProperties() const
    {
        std::vector<std::string> out;
        for (const auto& d : _d)
        {
            out.push_back(d.first);
        }
        return out;
    }

    std::vector<std::string> PropertySet::getIntProperties() const
    {
        std::vector<std::string> out;
        for (const auto& i : _i)
        {
            out.push_back(i.first);
        }
        return out;
    }

    OfxStatus PropertySet::setPointer(OfxPropertySetHandle handle, const char* property, int index, void* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->setPointer(property, index, value);
    }

    OfxStatus PropertySet::setString(OfxPropertySetHandle handle, const char* property, int index, const char* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->setString(property, index, value);
    }

    OfxStatus PropertySet::setDouble(OfxPropertySetHandle handle, const char* property, int index, double value)
    {
        return reinterpret_cast<PropertySet*>(handle)->setDouble(property, index, value);
    }

    OfxStatus PropertySet::setInt(OfxPropertySetHandle handle, const char* property, int index, int value)
    {
        return reinterpret_cast<PropertySet*>(handle)->setInt(property, index, value);
    }

    OfxStatus PropertySet::setPointerN(OfxPropertySetHandle handle, const char* property, int count, void* const* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->setPointerN(property, count, value);
    }

    OfxStatus PropertySet::setStringN(OfxPropertySetHandle handle, const char* property, int count, const char* const* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->setStringN(property, count, value);
    }

    OfxStatus PropertySet::setDoubleN(OfxPropertySetHandle handle, const char* property, int count, const double* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->setDoubleN(property, count, value);
    }

    OfxStatus PropertySet::setIntN(OfxPropertySetHandle handle, const char* property, int count, const int* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->setIntN(property, count, value);
    }

    OfxStatus PropertySet::getPointer(OfxPropertySetHandle handle, const char* property, int index, void** value)
    {
        return reinterpret_cast<PropertySet*>(handle)->getPointer(property, index, value);
    }

    OfxStatus PropertySet::getString(OfxPropertySetHandle handle, const char* property, int index, char** value)
    {
        return reinterpret_cast<PropertySet*>(handle)->getString(property, index, value);
    }

    OfxStatus PropertySet::getDouble(OfxPropertySetHandle handle, const char* property, int index, double* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->getDouble(property, index, value);
    }

    OfxStatus PropertySet::getInt(OfxPropertySetHandle handle, const char* property, int index, int* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->getInt(property, index, value);
    }

    OfxStatus PropertySet::getPointerN(OfxPropertySetHandle handle, const char* property, int count, void** value)
    {
        return reinterpret_cast<PropertySet*>(handle)->getPointerN(property, count, value);
    }

    OfxStatus PropertySet::getStringN(OfxPropertySetHandle handle, const char* property, int count, char** value)
    {
        return reinterpret_cast<PropertySet*>(handle)->getStringN(property, count, value);
    }

    OfxStatus PropertySet::getDoubleN(OfxPropertySetHandle handle, const char* property, int count, double* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->getDoubleN(property, count, value);
    }

    OfxStatus PropertySet::getIntN(OfxPropertySetHandle handle, const char* property, int count, int* value)
    {
        return reinterpret_cast<PropertySet*>(handle)->getIntN(property, count, value);
    }

    OfxStatus PropertySet::reset(OfxPropertySetHandle handle, const char* property)
    {
        return reinterpret_cast<PropertySet*>(handle)->reset(property);
    }

    OfxStatus PropertySet::getDimension(OfxPropertySetHandle handle, const char* property, int* count)
    {
        return reinterpret_cast<PropertySet*>(handle)->getDimension(property, count);
    }

    PropertySet bufToPropSet(const OIIO::ImageBuf& buf)
    {
        PropertySet out;
        out.setString(kOfxPropType, 0, kOfxTypeImage);

        const auto& spec = buf.spec();
        OfxRectI bounds;
        bounds.x1 = 0;
        bounds.x2 = spec.width;
        bounds.y1 = 0;
        bounds.y2 = spec.height;
        out.setIntN(kOfxImagePropBounds, 4, &bounds.x1);
        out.setIntN(kOfxImagePropRegionOfDefinition, 4, &bounds.x1);

        // The graph's images are not premultiplied: the comp premultiplies
        // what it is given.
        std::string components;
        std::string premult = kOfxImageOpaque;
        switch (spec.nchannels)
        {
        case 1: components = kOfxImageComponentAlpha; break;
        case 3: components = kOfxImageComponentRGB; break;
        case 4:
            components = kOfxImageComponentRGBA;
            premult = kOfxImageUnPreMultiplied;
            break;
        }
        out.setString(kOfxImageEffectPropComponents, 0, components.c_str());
        out.setString(kOfxImageEffectPropPreMultiplication, 0, premult.c_str());

        std::string pixelDepth;
        if (OIIO::TypeDesc::UINT8 == spec.format)
        {
            pixelDepth = kOfxBitDepthByte;
        }
        else if (OIIO::TypeDesc::UINT16 == spec.format)
        {
            pixelDepth = kOfxBitDepthShort;
        }
        else if (OIIO::TypeDesc::HALF == spec.format)
        {
            pixelDepth = kOfxBitDepthHalf;
        }
        else if (OIIO::TypeDesc::FLOAT == spec.format)
        {
            pixelDepth = kOfxBitDepthFloat;
        }
        out.setString(kOfxImageEffectPropPixelDepth, 0, pixelDepth.c_str());

        const double renderScale[] = { 1.0, 1.0 };
        out.setDoubleN(kOfxImageEffectPropRenderScale, 2, renderScale);
        out.setDouble(kOfxImagePropPixelAspectRatio, 0, 1.0);
        out.setString(kOfxImagePropField, 0, kOfxImageFieldNone);

        // OpenFX images run bottom up, and the buffer runs top down: the
        // data is the bottom row, and the row bytes step up the buffer.
        const int rowBytes = static_cast<int>(spec.scanline_bytes());
        char* pixels = (char*)buf.localpixels();
        if (pixels && spec.height > 0)
        {
            pixels += static_cast<ptrdiff_t>(spec.height - 1) * rowBytes;
        }
        out.setInt(kOfxImagePropRowBytes, 0, -rowBytes);
        out.setPointer(kOfxImagePropData, 0, pixels);

        return out;
    }
}
