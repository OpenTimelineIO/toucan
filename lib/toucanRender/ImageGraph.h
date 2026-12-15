// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#pragma once

#include <toucanRender/ImageEffect.h>
#include <toucanRender/ImageNode.h>
#include <toucanRender/TimelineWrapper.h>

#include <ftk/Core/Context.h>
#include <ftk/Core/LRUCache.h>

#include <opentimelineio/track.h>
#include <opentimelineio/transition.h>

#include <filesystem>
#include <memory>
#include <mutex>
#include <set>

namespace toucan
{
    //! An effect's input at a time: what the input belongs to (an effect or
    //! a transition), which input, and the time.
    struct EffectInputKey
    {
        const void* owner = nullptr;
        size_t input = 0;
        int64_t time = 0;
        double rate = 0.0;

        bool operator == (const EffectInputKey&) const;
    };
}

template<>
struct std::hash<toucan::EffectInputKey>
{
    size_t operator () (const toucan::EffectInputKey&) const;
};

namespace toucan
{
    //! Create image graphs from a timeline.
    class ImageGraph : public std::enable_shared_from_this<ImageGraph>
    {
    public:
        ImageGraph(
            const std::shared_ptr<ftk::Context>&,
            const std::filesystem::path&,
            const std::shared_ptr<TimelineWrapper>&);

        ~ImageGraph();

        //! Get the timeline image size.
        const IMATH_NAMESPACE::V2i& getImageSize() const;

        //! Get the timeline image channels.
        int getImageChannels() const;

        //! Get the timeline image data type.
        const std::string& getImageDataType() const;

        //! Get an image graph for the given time.
        std::shared_ptr<IImageNode> exec(
            const std::shared_ptr<ImageEffectHost>&,
            const OTIO_NS::RationalTime&,
            const OTIO_NS::Item* = nullptr);

    private:
        std::shared_ptr<IImageNode> _stack(const OTIO_NS::RationalTime&);

        std::shared_ptr<IImageNode> _track(
            const OTIO_NS::RationalTime&,
            const OTIO_NS::SerializableObject::Retainer<OTIO_NS::Track>&);

        std::shared_ptr<IImageNode> _item(
            const OTIO_NS::RationalTime&,
            const OTIO_NS::SerializableObject::Retainer<OTIO_NS::Item>&);

        std::shared_ptr<IImageNode> _media(
            const OTIO_NS::RationalTime&,
            const OTIO_NS::SerializableObject::Retainer<OTIO_NS::Item>&);

        ImageNodeAt _nodeAt(const ImageNodeAt&, const void* owner, size_t input);
        std::function<void(const OTIO_NS::RationalTime&, const OIIO::ImageBuf&)> _cacheAt(
            const void* owner,
            size_t input);

        OTIO_NS::RationalTime _timeWarps(
            const OTIO_NS::RationalTime&,
            const OTIO_NS::TimeRange&,
            const std::vector<OTIO_NS::SerializableObject::Retainer<OTIO_NS::Effect> >&);

        std::shared_ptr<IImageNode> _effects(
            const OTIO_NS::RationalTime&,
            const OTIO_NS::TimeRange&,
            const std::vector<OTIO_NS::SerializableObject::Retainer<OTIO_NS::Effect> >&,
            const std::shared_ptr<IImageNode>&,
            const ImageNodeAt&);

        std::weak_ptr<ftk::Context> _context;
        std::filesystem::path _path;
        std::shared_ptr<TimelineWrapper> _timelineWrapper;
        OTIO_NS::TimeRange _timeRange;
        IMATH_NAMESPACE::V2i _imageSize = IMATH_NAMESPACE::V2i(0, 0);
        int _imageChannels = 0;
        std::string _imageDataType;
        ftk::LRUCache<const OTIO_NS::MediaReference*, std::shared_ptr<IReadNode> > _readCache;
        std::set<std::string> _missingEffects;

        // Building is locked, for effects that build their inputs at other
        // times while they render; so is reading the cached media at another
        // time.
        std::recursive_mutex _buildMutex;
        std::shared_ptr<std::mutex> _readMutex = std::make_shared<std::mutex>();
        bool _fetching = false;

        // Plugin instances, by what they belong to.
        std::shared_ptr<ImageEffectInstanceCache> _instances;

        // Effects' inputs at other times, for effects that read them.
        std::mutex _cacheMutex;
        ftk::LRUCache<EffectInputKey, std::shared_ptr<const OIIO::ImageBuf> > _cache;

        // Temporary variables available during execution.
        std::shared_ptr<ImageEffectHost> _host;
        const OTIO_NS::Item* _itemNode = nullptr;
        std::shared_ptr<IImageNode> _outNode;
    };
}
