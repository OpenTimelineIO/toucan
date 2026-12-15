// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#pragma once

#include <toucanRender/ImageNode.h>
#include <toucanRender/Plugin.h>
#include <toucanRender/PropertySet.h>

#include <OpenFX/ofxImageEffect.h>
#include <OpenFX/ofxGPURender.h>

#include <opentimelineio/anyDictionary.h>
#include <opentime/timeRange.h>

#include <filesystem>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>

namespace toucan
{
    //! Image effect parameter: the declared OpenFX type, and the value as
    //! the default or the OTIO metadata gave it. The host converts between
    //! the two when the plugin asks, so JSON that says 1 where the plugin
    //! declared a double still reads as 1.0.
    struct ImageEffectParam
    {
        std::string type;
        std::any value;
        PropertySet props;

        //! A parametric parameter's curves: control points, key and value,
        //! in key order.
        std::vector<std::vector<std::pair<double, double> > > curves;

        //! Keyframes, in time order: the time in the effect's frames, and the
        //! value as the metadata gives it. With none the value is constant.
        std::vector<std::pair<double, std::any> > keys;

        //! How the value moves between keys: "linear", "smooth" or "step".
        std::string interpolation = "linear";

        //! Whether the plugin lets the parameter animate. If not, it has a
        //! value at each frame, but no keys.
        bool animates = true;

        //! The time of the instance's render, where paramGetValue() reads.
        double time = 0.0;
    };

    //! Get a number, or a list of numbers, however the metadata stored it.
    bool anyToDouble(const std::any&, double&);
    std::vector<double> anyToDoubles(const std::any&);

    //! Evaluate a monotone cubic through points in key order: it does not
    //! overshoot them, and it holds the end values outside them. With no
    //! points it is the identity.
    double evaluateMonotoneCubic(const std::vector<std::pair<double, double> >&, double x);

    //! Get whether a parameter steps from key to key rather than moving.
    bool isParamStepped(const ImageEffectParam&);

    //! Get a parameter's value at a time, from the key at or before it. This
    //! is the stored value, for parameters that step.
    const std::any& getParamStepValue(const ImageEffectParam&, double time);

    //! Get a parameter's numbers at a time.
    std::vector<double> getParamDoubles(const ImageEffectParam&, double time);

    //! Get the derivative of a parameter's numbers at a time.
    std::vector<double> getParamDerivative(const ImageEffectParam&, double time);

    //! Get the integral of a parameter's numbers over a time range.
    std::vector<double> getParamIntegral(const ImageEffectParam&, double time1, double time2);

    //! Image effect plugin.
    struct ImageEffectPlugin
    {
        std::shared_ptr<Plugin> plugin;
        OfxPlugin* ofxPlugin = nullptr;
        std::filesystem::path path;
        PropertySet propSet;
        std::vector<std::string> contexts;
        std::map<std::string, PropertySet> clipPropSets;
        std::map<std::string, std::string> paramTypes;
        std::map<std::string, ImageEffectParam> paramDefs;

        //! Held while an instance renders, for a plugin whose render is not
        //! thread safe.
        std::shared_ptr<std::mutex> renderMutex = std::make_shared<std::mutex>();

        //! Log an error from an action, the first time it happens: the graph
        //! is built for every frame.
        std::function<void(const std::string&)> logError;
    };

    //! Get the name of a status.
    std::string getStatusName(OfxStatus);

    //! Image effect clip: its properties, and its image while the instance
    //! renders.
    struct ImageEffectClip
    {
        PropertySet props;
        PropertySet image;
        bool hasImage = false;

        //! The time of the image being rendered, and how to get the clip's
        //! image at another time, converted the same way.
        double time = 0.0;
        std::function<OIIO::ImageBuf(double)> fetch;

        //! Images at other times, until the plugin releases them.
        struct Fetched
        {
            double time = 0.0;
            OIIO::ImageBuf buf;
            PropertySet props;
            int refs = 0;
        };
        std::list<Fetched> fetched;
        std::shared_ptr<std::mutex> mutex = std::make_shared<std::mutex>();
    };

    //! Get a clip's image at a time: the one being rendered, or one built at
    //! another time.
    OfxStatus getClipImage(ImageEffectClip&, double time, PropertySet**);

    //! Release an image from getClipImage().
    OfxStatus releaseClipImage(const PropertySet*);

    //! Release a clip's images when its render is done.
    void clearClipImages(ImageEffectClip&);

    class ImageEffectHost;
    struct ImageEffectInstance;

    //! Image effect handle.
    struct ImageEffectHandle
    {
        ImageEffectPlugin* plugin = nullptr;
        ImageEffectInstance* instance = nullptr;
    };

    //! Image effect instance. One instance renders the frames of the effect
    //! it belongs to.
    struct ImageEffectInstance
    {
        ImageEffectInstance(const std::shared_ptr<ImageEffectHost>&, ImageEffectPlugin&);
        ~ImageEffectInstance();

        //! The host, which stays loaded while its instances exist.
        std::shared_ptr<ImageEffectHost> host;
        ImageEffectPlugin* plugin = nullptr;
        ImageEffectHandle handle;
        std::string context;
        bool created = false;

        //! Held while the instance renders a frame.
        std::mutex mutex;

        //! The time the instance renders at, and the first and last times
        //! of its range.
        double time = 0.0;
        double firstTime = 0.0;
        double lastTime = 0.0;

        PropertySet propSet;
        std::map<std::string, ImageEffectParam> params;
        std::map<std::string, ImageEffectClip> clips;
    };

    class ImageEffectInstanceCache;

    //! Where an effect sits in the timeline.
    struct ImageEffectInfo
    {
        //! The time the effect renders at.
        OTIO_NS::RationalTime time;

        //! The range of the item, track or transition the effect belongs
        //! to, in the same time as the render time.
        OTIO_NS::TimeRange range;

        //! The timeline's image size.
        IMATH_NAMESPACE::V2i projectSize = IMATH_NAMESPACE::V2i(0, 0);

        //! Build each input at another time, for a plugin that asks for
        //! frames other than the one it renders. The time is in the effect's
        //! frames.
        std::vector<ImageNodeAt> inputsAt;

        //! Keep each input's image at a time, for the frames after it to
        //! read without building it again.
        std::vector<std::function<void(const OTIO_NS::RationalTime&, const OIIO::ImageBuf&)> > inputsCache;

        //! What the effect belongs to in the timeline, and where its
        //! instances are kept, so one instance renders all of its frames.
        const void* owner = nullptr;
        std::shared_ptr<ImageEffectInstanceCache> instances;
    };

    //! Image effect instances, by what they belong to.
    class ImageEffectInstanceCache
    {
    public:
        ImageEffectInstanceCache();

        std::shared_ptr<ImageEffectInstance> get(const void* owner, const ImageEffectPlugin*, size_t inputCount);
        void add(const void* owner, const ImageEffectPlugin*, size_t inputCount, const std::shared_ptr<ImageEffectInstance>&);

    private:
        struct Key
        {
            const void* owner = nullptr;
            const ImageEffectPlugin* plugin = nullptr;
            size_t inputCount = 0;

            bool operator == (const Key&) const;
        };
        std::mutex _mutex;
        std::list<std::pair<Key, std::shared_ptr<ImageEffectInstance> > > _items;
    };

    //! Create an image effect instance.
    std::shared_ptr<ImageEffectInstance> createImageEffectInstance(
        const std::shared_ptr<ImageEffectHost>&,
        ImageEffectPlugin&,
        const OTIO_NS::AnyDictionary& metaData,
        const std::vector<std::shared_ptr<IImageNode> >& inputs,
        const ImageEffectInfo&);

    //! Image effect node.
    class ImageEffectNode : public IImageNode
    {
    public:
        ImageEffectNode(
            ImageEffectPlugin&,
            const std::shared_ptr<ImageEffectInstance>&,
            const OTIO_NS::AnyDictionary& metaData,
            const std::string& name,
            const std::vector<std::shared_ptr<IImageNode> >& = {},
            const ImageEffectInfo& = ImageEffectInfo());

        virtual ~ImageEffectNode();

        OIIO::ImageBuf exec() override;

    private:
        ImageEffectPlugin& _plugin;
        std::shared_ptr<ImageEffectInstance> _instance;
        OTIO_NS::AnyDictionary _metaData;
        ImageEffectInfo _info;
    };
}
