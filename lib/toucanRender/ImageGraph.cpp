// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#include "ImageGraph.h"

#include "Comp.h"
#include "ImageEffectHost.h"
#include "Read.h"
#include "TimeWarp.h"
#include "TimelineAlgo.h"
#include "Util.h"

#include <ftk/Core/LogSystem.h>

#include <opentimelineio/clip.h>
#include <opentimelineio/externalReference.h>
#include <opentimelineio/gap.h>
#include <opentimelineio/generatorReference.h>
#include <opentimelineio/imageSequenceReference.h>
#include <opentimelineio/linearTimeWarp.h>

namespace toucan
{
    namespace
    {
        const std::string logPrefix = "toucan::ImageGraph";

        // A cached media read at another time: its own time is put back, so
        // the frame's graph still reads at the frame's time.
        class TimeNode : public IImageNode
        {
        public:
            TimeNode(
                const std::shared_ptr<IImageNode>& input,
                const OTIO_NS::RationalTime& time,
                const std::shared_ptr<std::mutex>& mutex) :
                IImageNode("Time", { input }),
                _mutex(mutex)
            {
                _time = time;
            }

            OIIO::ImageBuf exec() override
            {
                std::lock_guard<std::mutex> lock(*_mutex);
                const auto& input = _inputs[0];
                const OTIO_NS::RationalTime time = input->getTime();
                input->setTime(_time);
                OIIO::ImageBuf out = input->exec();
                input->setTime(time);
                return out;
            }

        private:
            std::shared_ptr<std::mutex> _mutex;
        };

        EffectInputKey getKey(const void* owner, size_t input, const OTIO_NS::RationalTime& time)
        {
            EffectInputKey out;
            out.owner = owner;
            out.input = input;
            out.time = std::llround(time.value() * 1000000.0);
            out.rate = time.rate();
            return out;
        }

        // An image from the cache.
        class CachedNode : public IImageNode
        {
        public:
            CachedNode(const std::shared_ptr<const OIIO::ImageBuf>& buf) :
                IImageNode("Cached"),
                _buf(buf)
            {}

            OIIO::ImageBuf exec() override
            {
                return *_buf;
            }

        private:
            std::shared_ptr<const OIIO::ImageBuf> _buf;
        };

        ImageEffectInfo getEffectInfo(
            const OTIO_NS::RationalTime& time,
            const OTIO_NS::TimeRange& range,
            const IMATH_NAMESPACE::V2i& projectSize,
            const void* owner,
            const std::shared_ptr<ImageEffectInstanceCache>& instances)
        {
            ImageEffectInfo out;
            out.time = time;
            out.range = range;
            out.projectSize = projectSize;
            out.owner = owner;
            out.instances = instances;
            return out;
        }

        // A transition's progress through its range, as keyframes, for
        // toucan's "value" parameter and OpenFX's "Transition" parameter.
        OTIO_NS::AnyDictionary getTransitionMetaData(
            const OTIO_NS::AnyDictionary& metaData,
            const OTIO_NS::TimeRange& range,
            double rate)
        {
            OTIO_NS::AnyDictionary out = metaData;
            out["value"] = 0.0;
            OTIO_NS::AnyDictionary toucan;
            const auto i = metaData.find("toucan");
            if (i != metaData.end() && i->second.type() == typeid(OTIO_NS::AnyDictionary))
            {
                toucan = std::any_cast<const OTIO_NS::AnyDictionary&>(i->second);
            }
            OTIO_NS::AnyDictionary keyframes;
            const auto j = toucan.find("keyframes");
            if (j != toucan.end() && j->second.type() == typeid(OTIO_NS::AnyDictionary))
            {
                keyframes = std::any_cast<const OTIO_NS::AnyDictionary&>(j->second);
            }
            const double start = range.start_time().rescaled_to(rate).value();
            const double end = start + range.duration().rescaled_to(rate).value();
            OTIO_NS::AnyDictionary progress;
            progress["keys"] = OTIO_NS::AnyVector{
                OTIO_NS::AnyVector{ start, 0.0 },
                OTIO_NS::AnyVector{ end, 1.0 } };
            keyframes["value"] = progress;
            keyframes[kOfxImageEffectTransitionParamName] = progress;
            toucan["keyframes"] = keyframes;
            out["toucan"] = toucan;
            return out;
        }

        std::string toImageDataType(const OIIO::TypeDesc& value)
        {
            std::string out = "Unknown";
            switch (value.basetype)
            {
            case OIIO::TypeDesc::UINT8:  out = "u8";    break;
            case OIIO::TypeDesc::UINT16: out = "u16";   break;
            case OIIO::TypeDesc::HALF:   out = "half";  break;
            case OIIO::TypeDesc::FLOAT:  out = "float"; break;
            }
            return out;
        }
    }

    bool EffectInputKey::operator == (const EffectInputKey& other) const
    {
        return owner == other.owner && input == other.input && time == other.time && rate == other.rate;
    }

    ImageGraph::ImageGraph(
        const std::shared_ptr<ftk::Context>& context,
        const std::filesystem::path& path,
        const std::shared_ptr<TimelineWrapper>& timelineWrapper) :
        _context(context),
        _path(path),
        _timelineWrapper(timelineWrapper),
        _timeRange(timelineWrapper->getTimeRange())
    {
        _readCache.setMax(20);
        _cache.setMax(512 * 1024 * 1024);
        _instances = std::make_shared<ImageEffectInstanceCache>();

        // Get the image information from the first video clip.
        for (auto clip : getVideoClips(_timelineWrapper->getTimeline()))
        {
            if (auto externalRef = dynamic_cast<OTIO_NS::ExternalReference*>(clip->media_reference()))
            {
                std::shared_ptr<IReadNode> read;
                try
                {
                    read = _timelineWrapper->createReadNode(externalRef);
                }
                catch (const std::exception& e)
                {
                    _context.lock()->getSystem<ftk::LogSystem>()->print(
                        logPrefix,
                        e.what(),
                        ftk::LogType::Error);
                }
                if (read)
                {
                    const auto& spec = read->getSpec();
                    if (spec.width > 0)
                    {
                        _imageSize.x = spec.width;
                        _imageSize.y = spec.height;
                        _imageChannels = spec.nchannels;
                        _imageDataType = toImageDataType(spec.format);
                        break;
                    }
                }
            }
            else if (auto sequenceRef = dynamic_cast<OTIO_NS::ImageSequenceReference*>(clip->media_reference()))
            {
                std::shared_ptr<IReadNode> read;
                try
                {
                    read = _timelineWrapper->createReadNode(sequenceRef);
                }
                catch (const std::exception& e)
                {
                    _context.lock()->getSystem<ftk::LogSystem>()->print(
                        logPrefix,
                        e.what(),
                        ftk::LogType::Error);
                }
                if (read)
                {
                    const auto& spec = read->getSpec();
                    if (spec.width > 0)
                    {
                        _imageSize.x = spec.width;
                        _imageSize.y = spec.height;
                        _imageChannels = spec.nchannels;
                        _imageDataType = toImageDataType(spec.format);
                        break;
                    }
                }
            }
            else if (auto generatorRef = dynamic_cast<OTIO_NS::GeneratorReference*>(clip->media_reference()))
            {
                auto parameters = generatorRef->parameters();
                auto i = parameters.find("size");
                if (i != parameters.end() && i->second.has_value())
                {
                    anyToVec(std::any_cast<OTIO_NS::AnyVector>(i->second), _imageSize);
                    //! \bug Hard coded:
                    _imageChannels = 4;
                    _imageDataType = toImageDataType(OIIO::TypeDesc::UINT8);
                    break;
                }
            }
        }
    }

    ImageGraph::~ImageGraph()
    {}

    const IMATH_NAMESPACE::V2i& ImageGraph::getImageSize() const
    {
        return _imageSize;
    }

    int ImageGraph::getImageChannels() const
    {
        return _imageChannels;
    }

    const std::string& ImageGraph::getImageDataType() const
    {
        return _imageDataType;
    }

    std::shared_ptr<IImageNode> ImageGraph::exec(
        const std::shared_ptr<ImageEffectHost>& host,
        const OTIO_NS::RationalTime& time,
        const OTIO_NS::Item* itemNode)
    {
        std::lock_guard<std::recursive_mutex> lock(_buildMutex);
        _host = host;
        _itemNode = itemNode;

        // Effects render at the time of what they belong to, before its time
        // warps: their keyframes follow the edit, not the retimed media.
        auto stack = _timelineWrapper->getTimeline()->tracks();
        const auto& stackEffects = stack->effects();
        const OTIO_NS::RationalTime stackTime = time - _timeRange.start_time();
        auto node = _stack(_timeWarps(stackTime, stack->available_range(), stackEffects));

        // Add the stack effects.
        node = _effects(
            stackTime,
            stack->trimmed_range(),
            stackEffects,
            node,
            [this](const OTIO_NS::RationalTime& t)
            {
                auto stack = _timelineWrapper->getTimeline()->tracks();
                return _stack(_timeWarps(t, stack->available_range(), stack->effects()));
            });

        // Clean up.
        _host.reset();
        _itemNode = nullptr;
        if (_outNode)
        {
            node = _outNode;
        }
        _outNode.reset();

        return node;
    }

    std::shared_ptr<IImageNode> ImageGraph::_stack(const OTIO_NS::RationalTime& t)
    {
        // Set the background color.
        auto stack = _timelineWrapper->getTimeline()->tracks();
        OTIO_NS::AnyDictionary metaData;
        metaData["size"] = vecToAny(_imageSize);
        metaData["color"] = vecToAny(IMATH_NAMESPACE::V4f(0.F, 0.F, 0.F, 1.F));
        auto node = _host->createNode(
            metaData,
            "toucan:Fill",
            {},
            getEffectInfo(t, OTIO_NS::TimeRange(), _imageSize, stack, _instances));

        // Loop over the tracks.
        for (const auto& i : stack->children())
        {
            if (auto track = OTIO_NS::dynamic_retainer_cast<OTIO_NS::Track>(i))
            {
                if (track->kind() == OTIO_NS::Track::Kind::video && !track->find_clips().empty())
                {
                    // Process this track, after its time warps.
                    const auto& trackEffects = track->effects();
                    auto trackAt = [this, track](const OTIO_NS::RationalTime& t)
                    {
                        const auto& trackEffects = track->effects();
                        return _track(
                            trackEffects.empty() ? t : _timeWarps(t, track->available_range(), trackEffects),
                            track);
                    };
                    auto trackNode = trackAt(t);

                    // Add the track effects.
                    trackNode = _effects(t, track->trimmed_range(), trackEffects, trackNode, trackAt);

                    // Composite this track over the previous track.
                    std::vector<std::shared_ptr<IImageNode> > nodes;
                    if (trackNode)
                    {
                        nodes.push_back(trackNode);
                    }
                    if (node)
                    {
                        nodes.push_back(node);
                    }
                    auto comp = std::make_shared<CompNode>(nodes);
                    comp->setPremult(true);
                    node = comp;
                }
            }
        }
        return node;
    }

    std::shared_ptr<IImageNode> ImageGraph::_track(
        const OTIO_NS::RationalTime& time,
        const OTIO_NS::SerializableObject::Retainer<OTIO_NS::Track>& track)
    {
        std::shared_ptr<IImageNode> out;

        // Find the item for the given time. The previous and next items are
        // also tracked for handling transitions.
        OTIO_NS::SerializableObject::Retainer<OTIO_NS::Item> item;
        OTIO_NS::SerializableObject::Retainer<OTIO_NS::Composable> prev;
        OTIO_NS::SerializableObject::Retainer<OTIO_NS::Composable> prev2;
        OTIO_NS::SerializableObject::Retainer<OTIO_NS::Composable> next;
        OTIO_NS::SerializableObject::Retainer<OTIO_NS::Composable> next2;
        const auto& children = track->children();
        for (size_t i = 0; i < children.size(); ++i)
        {
            if ((item = OTIO_NS::dynamic_retainer_cast<OTIO_NS::Item>(children[i])))
            {
                const auto trimmedRangeInParent = item->trimmed_range_in_parent();
                if (trimmedRangeInParent.has_value() && trimmedRangeInParent.value().contains(time))
                {
                    out = _item(
                        track->transformed_time(time, item),
                        item);
                    if (i > 0)
                    {
                        prev = children[i - 1];
                    }
                    if (i > 1)
                    {
                        prev2 = children[i - 2];
                    }
                    if (i < (children.size() - 1))
                    {
                        next = children[i + 1];
                    }
                    if (children.size() > 1 && i < (children.size() - 2))
                    {
                        next2 = children[i + 2];
                    }
                    break;
                }
            }
        }

        // Handle transitions.
        if (item && out)
        {
            if (auto prevTransition = OTIO_NS::dynamic_retainer_cast<OTIO_NS::Transition>(prev))
            {
                const auto trimmedRangeInParent = prevTransition->trimmed_range_in_parent();
                if (trimmedRangeInParent.has_value() && trimmedRangeInParent.value().contains(time))
                {
                    if (auto prevItem = OTIO_NS::dynamic_retainer_cast<OTIO_NS::Item>(prev2))
                    {
                        auto a = _item(
                            track->transformed_time(time, prevItem),
                            prevItem);

                        const auto metaData = getTransitionMetaData(
                            prevTransition->metadata(),
                            trimmedRangeInParent.value(),
                            time.rate());
                        ImageEffectInfo info = getEffectInfo(
                            time,
                            trimmedRangeInParent.value(),
                            _imageSize,
                            prevTransition.value,
                            _instances);
                        const size_t otherIndex = 0;
                        auto otherAt = _nodeAt([this, track, other = prevItem](const OTIO_NS::RationalTime& t)
                        {
                            return _item(track->transformed_time(t, other), other);
                        }, prevTransition.value, otherIndex);
                        auto itemAt = _nodeAt([this, track, item](const OTIO_NS::RationalTime& t)
                        {
                            return _item(track->transformed_time(t, item), item);
                        }, prevTransition.value, 1 - otherIndex);
                        info.inputsCache = { _cacheAt(prevTransition.value, 0), _cacheAt(prevTransition.value, 1) };
                        info.inputsAt = { otherAt, itemAt };
                        auto node = _host->createNode(
                            metaData,
                            prevTransition->transition_type(),
                            { a, out },
                            info);
                        if (!node)
                        {
                            node = _host->createNode(
                                metaData,
                                "toucan:Dissolve",
                                { a, out },
                                info);
                        }
                        out = node;
                    }
                }
            }
            if (auto nextTransition = OTIO_NS::dynamic_retainer_cast<OTIO_NS::Transition>(next))
            {
                const auto trimmedRangeInParent = nextTransition->trimmed_range_in_parent();
                if (trimmedRangeInParent.has_value() && trimmedRangeInParent.value().contains(time))
                {
                    if (auto nextItem = OTIO_NS::dynamic_retainer_cast<OTIO_NS::Item>(next2))
                    {
                        auto b = _item(
                            track->transformed_time(time, nextItem),
                            nextItem);

                        const auto metaData = getTransitionMetaData(
                            nextTransition->metadata(),
                            trimmedRangeInParent.value(),
                            time.rate());
                        ImageEffectInfo info = getEffectInfo(
                            time,
                            trimmedRangeInParent.value(),
                            _imageSize,
                            nextTransition.value,
                            _instances);
                        const size_t otherIndex = 1;
                        auto otherAt = _nodeAt([this, track, other = nextItem](const OTIO_NS::RationalTime& t)
                        {
                            return _item(track->transformed_time(t, other), other);
                        }, nextTransition.value, otherIndex);
                        auto itemAt = _nodeAt([this, track, item](const OTIO_NS::RationalTime& t)
                        {
                            return _item(track->transformed_time(t, item), item);
                        }, nextTransition.value, 1 - otherIndex);
                        info.inputsCache = { _cacheAt(nextTransition.value, 0), _cacheAt(nextTransition.value, 1) };
                        info.inputsAt = { itemAt, otherAt };
                        auto node = _host->createNode(
                            metaData,
                            nextTransition->transition_type(),
                            { out, b },
                            info);
                        if (!node)
                        {
                            node = _host->createNode(
                                metaData,
                                "toucan:Dissolve",
                                { out, b },
                                info);
                        }
                        out = node;
                    }
                }
            }
        }

        return out;
    }

    std::shared_ptr<IImageNode> ImageGraph::_item(
        const OTIO_NS::RationalTime& time,
        const OTIO_NS::SerializableObject::Retainer<OTIO_NS::Item>& item)
    {
        auto out = _media(time, item);

        // Add the effects.
        out = _effects(
            time,
            item->trimmed_range(),
            item->effects(),
            out,
            [this, item](const OTIO_NS::RationalTime& t)
            {
                return _media(t, item);
            });

        if (item == _itemNode)
        {
            _outNode = out;
        }

        return out;
    }

    ImageNodeAt ImageGraph::_nodeAt(const ImageNodeAt& build, const void* owner, size_t input)
    {
        // Built later, while the frame's graph renders: the graph may be
        // gone by then, and the host has to be put back. An image already
        // in the cache is not built again; the effect that reads it keeps
        // it there.
        std::weak_ptr<ImageGraph> weak = weak_from_this();
        auto host = _host;
        return [weak, host, build, owner, input](const OTIO_NS::RationalTime& t) -> std::shared_ptr<IImageNode>
        {
            std::shared_ptr<IImageNode> out;
            if (auto graph = weak.lock())
            {
                {
                    std::lock_guard<std::mutex> lock(graph->_cacheMutex);
                    std::shared_ptr<const OIIO::ImageBuf> buf;
                    if (graph->_cache.get(getKey(owner, input, t), buf))
                    {
                        return std::make_shared<CachedNode>(buf);
                    }
                }
                std::lock_guard<std::recursive_mutex> lock(graph->_buildMutex);
                const auto prevHost = graph->_host;
                const auto prevItemNode = graph->_itemNode;
                const bool prevFetching = graph->_fetching;
                graph->_host = host;
                graph->_itemNode = nullptr;
                graph->_fetching = true;
                try
                {
                    out = build(t);
                }
                catch (const std::exception&)
                {}
                graph->_host = prevHost;
                graph->_itemNode = prevItemNode;
                graph->_fetching = prevFetching;
            }
            return out;
        };
    }

    std::function<void(const OTIO_NS::RationalTime&, const OIIO::ImageBuf&)> ImageGraph::_cacheAt(
        const void* owner,
        size_t input)
    {
        std::weak_ptr<ImageGraph> weak = weak_from_this();
        return [weak, owner, input](const OTIO_NS::RationalTime& t, const OIIO::ImageBuf& buf)
        {
            if (auto graph = weak.lock())
            {
                const auto& spec = buf.spec();
                if (spec.width > 0 && spec.height > 0)
                {
                    std::lock_guard<std::mutex> lock(graph->_cacheMutex);
                    graph->_cache.add(
                        getKey(owner, input, t),
                        std::make_shared<const OIIO::ImageBuf>(buf),
                        std::max(static_cast<size_t>(1), static_cast<size_t>(spec.image_bytes())));
                }
            }
        };
    }

    std::shared_ptr<IImageNode> ImageGraph::_media(
        const OTIO_NS::RationalTime& time,
        const OTIO_NS::SerializableObject::Retainer<OTIO_NS::Item>& item)
    {
        std::shared_ptr<IImageNode> out;

        // A cached read is set to the time, unless an effect is building
        // its input at another time while the frame's graph renders.
        auto readAt = [this](const std::shared_ptr<IReadNode>& read, const OTIO_NS::RationalTime& t)
            -> std::shared_ptr<IImageNode>
        {
            if (_fetching)
            {
                return std::make_shared<TimeNode>(read, t, _readMutex);
            }
            read->setTime(t);
            return read;
        };

        OTIO_NS::RationalTime t = time;

        // Apply time warps.
        const auto& effects = item->effects();
        t = _timeWarps(t, item->available_range(), effects);

        // Get the media.
        if (auto clip = OTIO_NS::dynamic_retainer_cast<OTIO_NS::Clip>(item))
        {
            auto mediaRef = clip->media_reference();
            if (auto externalRef = dynamic_cast<OTIO_NS::ExternalReference*>(mediaRef))
            {
                std::shared_ptr<IReadNode> read;
                if (!_readCache.get(externalRef, read))
                {
                    try
                    {
                        read = _timelineWrapper->createReadNode(externalRef);
                    }
                    catch (const std::exception& e)
                    {
                        _context.lock()->getSystem<ftk::LogSystem>()->print(
                            logPrefix,
                            e.what(),
                            ftk::LogType::Error);
                    }
                    // Cached either way: media that did not open is not
                    // opened, and logged, again on every frame.
                    _readCache.add(externalRef, read);
                }
                if (read)
                {
                    //! \bug Workaround for files that are missing timecode.
                    if (clip->available_range().start_time() !=
                        read->getTimeRange().start_time())
                    {
                        t -= clip->available_range().start_time();
                    }

                    out = readAt(read, t);
                }
            }
            else if (auto sequenceRef = dynamic_cast<OTIO_NS::ImageSequenceReference*>(mediaRef))
            {
                std::shared_ptr<IReadNode> read;
                if (!_readCache.get(sequenceRef, read))
                {
                    try
                    {
                        read = _timelineWrapper->createReadNode(sequenceRef);
                    }
                    catch (const std::exception& e)
                    {
                        _context.lock()->getSystem<ftk::LogSystem>()->print(
                            logPrefix,
                            e.what(),
                            ftk::LogType::Error);
                    }
                    // Cached either way: media that did not open is not
                    // opened, and logged, again on every frame.
                    _readCache.add(sequenceRef, read);
                }
                if (read)
                {
                    out = readAt(read, t);
                }
            }
            else if (auto generatorRef = dynamic_cast<OTIO_NS::GeneratorReference*>(mediaRef))
            {
                out = _host->createNode(
                    generatorRef->parameters(),
                    generatorRef->generator_kind(),
                    {},
                    getEffectInfo(t, item->trimmed_range(), _imageSize, generatorRef, _instances));
            }
        }
        else if (auto gap = OTIO_NS::dynamic_retainer_cast<OTIO_NS::Gap>(item))
        {
            OTIO_NS::AnyDictionary metaData;
            metaData["size"] = vecToAny(_imageSize);
            out = _host->createNode(
                metaData,
                "toucan:Fill",
                {},
                getEffectInfo(time, item->trimmed_range(), _imageSize, gap.value, _instances));
        }

        return out;
    }

    OTIO_NS::RationalTime ImageGraph::_timeWarps(
        const OTIO_NS::RationalTime& time,
        const OTIO_NS::TimeRange& timeRange,
        const std::vector<OTIO_NS::SerializableObject::Retainer<OTIO_NS::Effect> >& effects)
    {
        OTIO_NS::RationalTime out = time;
        for (const auto& effect : effects)
        {
            if (auto linearTimeWarp = dynamic_cast<OTIO_NS::LinearTimeWarp*>(effect.value))
            {
                // Scaled about the range start, which is then put back: a
                // sequence that starts at frame 1001 warps within itself
                // rather than towards frame 0.
                const double s = linearTimeWarp->time_scalar();
                const OTIO_NS::RationalTime start = timeRange.start_time().rescaled_to(time.rate());
                out = OTIO_NS::RationalTime(
                    start.value() + (out - start).value() * s,
                    time.rate()).round();
            }
        }
        return out;
    }

    std::shared_ptr<IImageNode> ImageGraph::_effects(
        const OTIO_NS::RationalTime& time,
        const OTIO_NS::TimeRange& range,
        const std::vector<OTIO_NS::SerializableObject::Retainer<OTIO_NS::Effect> >& effects,
        const std::shared_ptr<IImageNode>& input,
        const ImageNodeAt& inputAt)
    {
        std::shared_ptr<IImageNode> out = input;
        ImageNodeAt build = inputAt;
        for (const auto& effect : effects)
        {
            const ImageNodeAt at = _nodeAt(build, effect.value, 0);
            const auto cacheAt = _cacheAt(effect.value, 0);
            ImageEffectInfo info = getEffectInfo(time, range, _imageSize, effect.value, _instances);
            info.inputsAt = { at };
            info.inputsCache = { cacheAt };
            if (auto imageEffect = _host->createNode(
                effect->metadata(),
                effect->effect_name(),
                { out },
                info))
            {
                out = imageEffect;

                // The next effect's input at another time is this effect,
                // over its own input at that time.
                build = [this, effect, range, at, cacheAt](const OTIO_NS::RationalTime& t)
                {
                    ImageEffectInfo info = getEffectInfo(t, range, _imageSize, effect.value, _instances);
                    info.inputsAt = { at };
                    info.inputsCache = { cacheAt };
                    auto input = at ? at(t) : nullptr;
                    auto node = _host->createNode(
                        effect->metadata(),
                        effect->effect_name(),
                        { input },
                        info);
                    return node ? node : input;
                };
            }
            else if (!dynamic_cast<OTIO_NS::TimeEffect*>(effect.value) &&
                _missingEffects.insert(effect->effect_name()).second)
            {
                // Once per effect: the graph is built for every frame.
                if (auto context = _context.lock())
                {
                    context->getSystem<ftk::LogSystem>()->print(
                        logPrefix,
                        "No plugin for the effect \"" + effect->effect_name() + "\", which is skipped",
                        ftk::LogType::Warning);
                }
            }
        }
        return out;
    }
}

size_t std::hash<toucan::EffectInputKey>::operator () (const toucan::EffectInputKey& key) const
{
    size_t out = std::hash<const void*>()(key.owner);
    out ^= std::hash<size_t>()(key.input) + 0x9e3779b9 + (out << 6) + (out >> 2);
    out ^= std::hash<int64_t>()(key.time) + 0x9e3779b9 + (out << 6) + (out >> 2);
    out ^= std::hash<double>()(key.rate) + 0x9e3779b9 + (out << 6) + (out >> 2);
    return out;
}
