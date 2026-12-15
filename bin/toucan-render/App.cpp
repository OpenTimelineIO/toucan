// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#include "App.h"

#include <toucanRender/FFmpegAudioWrite.h>
#include <toucanRender/FFmpegWrite.h>
#include <toucanRender/Read.h>
#include <toucanRender/Util.h>

#include <ftk/Core/Time.h>

#include <OpenImageIO/imagebufalgo.h>

extern "C"
{
#include <libavutil/imgutils.h>

} // extern "C"

#include <cmath>
#include <stdio.h>

namespace toucan
{
    namespace
    {
        const std::map<std::string, OIIO::ImageSpec> rawSpecs =
        {
            { "rgb24", OIIO::ImageSpec(0, 0, 3, OIIO::TypeDesc::BASETYPE::UINT8) },
            { "rgba", OIIO::ImageSpec(0, 0, 4, OIIO::TypeDesc::BASETYPE::UINT8) },
            { "rgb48", OIIO::ImageSpec(0, 0, 3, OIIO::TypeDesc::BASETYPE::UINT16) },
            { "rgba64", OIIO::ImageSpec(0, 0, 4, OIIO::TypeDesc::BASETYPE::UINT16) },
            { "rgbaf16", OIIO::ImageSpec(0, 0, 4, OIIO::TypeDesc::BASETYPE::HALF) },
            { "rgbf32", OIIO::ImageSpec(0, 0, 3, OIIO::TypeDesc::BASETYPE::FLOAT) },
            { "rgbaf32", OIIO::ImageSpec(0, 0, 4, OIIO::TypeDesc::BASETYPE::FLOAT) }
        };

        const std::map<std::string, OIIO::ImageSpec> y4mSpecs =
        {
            { "422", OIIO::ImageSpec(0, 0, 3, OIIO::TypeDesc::BASETYPE::UINT8) },
            { "444", OIIO::ImageSpec(0, 0, 3, OIIO::TypeDesc::BASETYPE::UINT8) },
            { "444alpha", OIIO::ImageSpec(0, 0, 4, OIIO::TypeDesc::BASETYPE::UINT8) },
            { "444p16", OIIO::ImageSpec(0, 0, 3, OIIO::TypeDesc::BASETYPE::UINT16) }
        };
    }

    void App::_init(
        const std::shared_ptr<ftk::Context>& context,
        std::vector<std::string>& argv)
    {
        _cmdLine.input = ftk::CmdLineArg<std::string>::create(
            "input",
            "Input .otio file.");
        _cmdLine.output = ftk::CmdLineArg<std::string>::create(
            "output",
            "Output image or movie file. Use a dash ('-') to write raw frames or y4m to stdout.");

        std::vector<std::string> rawList;
        for (const auto& spec : rawSpecs)
        {
            rawList.push_back(spec.first);
        }
        std::vector<std::string> y4mList;
        for (const auto& spec : y4mSpecs)
        {
            y4mList.push_back(spec.first);
        }
        _cmdLine.videoCodec = ftk::CmdLineOption<std::string>::create(
            std::vector<std::string>{ "-vcodec" },
            "Set the video codec.",
            "",
            "MJPEG",
            ftk::join(ffmpeg::getVideoCodecStrings(), ", "));
        _cmdLine.printStart = ftk::CmdLineFlag::create(
            std::vector<std::string>{ "-print_start" },
            "Print the timeline start time and exit.");
        _cmdLine.printDuration = ftk::CmdLineFlag::create(
            std::vector<std::string>{ "-print_duration" },
            "Print the timeline duration and exit.");
        _cmdLine.printRate = ftk::CmdLineFlag::create(
            std::vector<std::string>{ "-print_rate" },
            "Print the timeline frame rate and exit.");
        _cmdLine.printSize = ftk::CmdLineFlag::create(
            std::vector<std::string>{ "-print_size" },
            "Print the timeline image size.");
        _cmdLine.raw = ftk::CmdLineOption<std::string>::create(
            std::vector<std::string>{ "-raw" },
            "Raw pixel format to send to stdout.",
            "",
            std::optional<std::string>(),
            ftk::join(rawList, ", "));
        _cmdLine.y4m = ftk::CmdLineOption<std::string>::create(
            std::vector<std::string>{ "-y4m" },
            "y4m format to send to stdout.",
            "",
            std::optional<std::string>(),
            ftk::join(y4mList, ", "));
        _cmdLine.verbose = ftk::CmdLineFlag::create(
            std::vector<std::string>{ "-v" },
            "Print verbose output.");

        _cmdLine.audioCodec = ftk::CmdLineOption<std::string>::create(
            std::vector<std::string>{ "-acodec" },
            "Set the audio codec.",
            "",
            "pcm_s16le",
            ftk::join(ffmpeg::getAudioCodecStrings(), ", "));
        _cmdLine.audioSampleRate = ftk::CmdLineOption<int>::create(
            std::vector<std::string>{ "-arate" },
            "Set the audio sample rate.",
            "",
            48000);
        _cmdLine.audioChannelCount = ftk::CmdLineOption<int>::create(
            std::vector<std::string>{ "-achannels" },
            "Set the audio channel count.",
            "",
            2);
        _cmdLine.audioFile = ftk::CmdLineOption<std::string>::create(
            std::vector<std::string>{ "-afile" },
            "Write audio to a separate file.");
        _cmdLine.noAudio = ftk::CmdLineFlag::create(
            std::vector<std::string>{ "-no_audio" },
            "Disable audio output.");

        IApp::_init(
            context,
            argv,
            "toucan-render",
            "Render timeline files",
            { _cmdLine.input, _cmdLine.output },
            {
                _cmdLine.videoCodec,
                _cmdLine.printStart,
                _cmdLine.printDuration,
                _cmdLine.printRate,
                _cmdLine.printSize,
                _cmdLine.raw,
                _cmdLine.y4m,
                _cmdLine.verbose,
                _cmdLine.audioCodec,
                _cmdLine.audioSampleRate,
                _cmdLine.audioChannelCount,
                _cmdLine.audioFile,
                _cmdLine.noAudio
            });

        if (_cmdLine.output->hasValue() && _cmdLine.output->getValue() == "-")
        {
            _cmdLine.outputRaw = true;
        }
    }

    App::App()
    {}

    App::~App()
    {
        if (_swsContext)
        {
            sws_freeContext(_swsContext);
        }
        if (_avFrame2)
        {
            av_frame_free(&_avFrame2);
        }
        if (_avFrame)
        {
            av_frame_free(&_avFrame);
        }
    }

    std::shared_ptr<App> App::create(
        const std::shared_ptr<ftk::Context>& context,
        std::vector<std::string>& argv)
    {
        auto out = std::shared_ptr<App>(new App);
        out->_init(context, argv);
        return out;
    }

    void App::run()
    {
        const std::filesystem::path parentPath = std::filesystem::path(getExeName()).parent_path();
        const std::filesystem::path inputPath(_cmdLine.input->getValue());
        const std::filesystem::path outputPath(_cmdLine.output->getValue());
        const auto outputSplit = splitFileNameNumber(outputPath.stem().string());
        const int outputStartFrame = atoi(outputSplit.second.c_str());
        const size_t outputNumberPadding = getNumberPadding(outputSplit.second);

        // Print the log to stderr: warnings and errors always, and with -v
        // everything.
        auto logSystem = _context->getSystem<ftk::LogSystem>();
        const bool verbose = _cmdLine.verbose->found();
        _logObserver = ftk::ListObserver<ftk::LogItem>::create(
            logSystem->observeLogItems(),
            [verbose](const std::vector<ftk::LogItem>& items)
            {
                for (const auto& item : items)
                {
                    if (verbose || item.type != ftk::LogType::Message)
                    {
                        std::cerr << ftk::getLabel(item) << std::endl;
                    }
                }
            });

        // Open the timeline.
        _timelineWrapper = std::make_shared<TimelineWrapper>(inputPath);

        // Get time values.
        const OTIO_NS::TimeRange& timeRange = _timelineWrapper->getTimeRange();
        const OTIO_NS::RationalTime timeInc(1.0, timeRange.duration().rate());
        const int frames = timeRange.duration().value();

        // Create the image graph.
        _graph = std::make_shared<ImageGraph>(
            _context,
            inputPath.parent_path(),
            _timelineWrapper);
        const IMATH_NAMESPACE::V2d imageSize = _graph->getImageSize();

        // Print information.
        if (_cmdLine.printStart->found())
        {
            std::cout << timeRange.start_time().value() << std::endl;
            return;
        }
        else if (_cmdLine.printDuration->found())
        {
            std::cout << timeRange.duration().value() << std::endl;
            return;
        }
        else if (_cmdLine.printRate->found())
        {
            std::cout << timeRange.duration().rate() << std::endl;
            return;
        }
        else if (_cmdLine.printSize->found())
        {
            std::cout << imageSize.x << "x" << imageSize.y << std::endl;
            return;
        }

        // Audio settings.
        const int audioSampleRate = _cmdLine.audioSampleRate->hasValue() ?
            _cmdLine.audioSampleRate->getValue() : 48000;
        const int audioChannelCount = _cmdLine.audioChannelCount->hasValue() ?
            _cmdLine.audioChannelCount->getValue() : 2;

        // Create the audio graph.
        if (!_cmdLine.noAudio->found())
        {
            _audioGraph = std::make_shared<AudioGraph>(
                _context,
                inputPath.parent_path(),
                _timelineWrapper,
                audioSampleRate,
                audioChannelCount);
        }

        // Create the image host.
        _host = std::make_shared<ImageEffectHost>(_context, getOpenFXPluginPaths(getExeName()));
        logSystem->tick();

        // Audio codec.
        ffmpeg::AudioCodec audioCodec = ffmpeg::AudioCodec::PCM_S16LE;
        if (_cmdLine.audioCodec->hasValue())
        {
            ffmpeg::fromString(_cmdLine.audioCodec->getValue(), audioCodec);
        }

        const bool includeAudio = _audioGraph && _audioGraph->hasAudio();

        // Open the movie file.
        std::shared_ptr<ffmpeg::Write> ffWrite;
        if (hasExtension(outputPath.extension().string(), MovieReadNode::getExtensions()))
        {
            ffmpeg::VideoCodec videoCodec = ffmpeg::VideoCodec::MJPEG;
            if (_cmdLine.videoCodec->hasValue())
            {
                ffmpeg::fromString(_cmdLine.videoCodec->getValue(), videoCodec);
            }
            ffWrite = std::make_shared<ffmpeg::Write>(
                outputPath,
                OIIO::ImageSpec(imageSize.x, imageSize.y, 3),
                timeRange,
                videoCodec,
                includeAudio ? audioSampleRate : 0,
                includeAudio ? audioChannelCount : 0,
                audioCodec);
        }

        // Open the separate audio file.
        std::shared_ptr<ffmpeg::AudioWrite> audioFileWrite;
        if (_cmdLine.audioFile->hasValue() && includeAudio)
        {
            audioFileWrite = std::make_shared<ffmpeg::AudioWrite>(
                std::filesystem::path(_cmdLine.audioFile->getValue()),
                audioSampleRate,
                audioChannelCount,
                audioCodec);
        }

        // Render the timeline frames.
        if (_cmdLine.y4m->hasValue())
        {
            _writeY4mHeader();
        }
        for (OTIO_NS::RationalTime time = timeRange.start_time();
            time <= timeRange.end_time_inclusive();
            time += timeInc)
        {
            if (!_cmdLine.outputRaw)
            {
                std::cout << (time - timeRange.start_time()).value() << "/" <<
                    timeRange.duration().value() << std::endl;
            }

            if (auto node = _graph->exec(_host, time))
            {
                // Execute the graph.
                const auto buf = node->exec();
                logSystem->tick();

                // Save the image.
                if (!_cmdLine.outputRaw)
                {
                    if (ffWrite)
                    {
                        ffWrite->writeImage(buf, time);
                    }
                    else
                    {
                        const std::string fileName = getSequenceFrame(
                            outputPath.parent_path().string(),
                            outputSplit.first,
                            outputStartFrame + time.to_frames(),
                            outputNumberPadding,
                            outputPath.extension().string());
                        if (!buf.write(fileName))
                        {
                            throw std::runtime_error(buf.geterror());
                        }
                    }
                }
                else if (_cmdLine.raw->hasValue())
                {
                    _writeRawFrame(buf);
                }
                else if (_cmdLine.y4m->hasValue())
                {
                    _writeY4mFrame(buf);
                }
            }

            // Render and write audio for this frame. The sample count comes
            // from the frame's position, so at rates like 29.97 the counts
            // alternate and the audio stays in step with the video instead of
            // running long by the rounding every frame.
            if (includeAudio)
            {
                const int64_t sampleStart = std::llround(
                    (time - timeRange.start_time()).rescaled_to(audioSampleRate).value());
                const int64_t sampleEnd = std::llround(
                    (time + timeInc - timeRange.start_time()).rescaled_to(audioSampleRate).value());
                const AudioBuffer audioBuf = _audioGraph->exec(
                    time,
                    static_cast<int>(sampleEnd - sampleStart));

                if (ffWrite)
                {
                    ffWrite->writeAudio(audioBuf);
                }
                if (audioFileWrite)
                {
                    audioFileWrite->writeAudio(audioBuf);
                }
            }
        }
    }

    void App::_writeRawFrame(const OIIO::ImageBuf& buf)
    {
        const OIIO::ImageBuf* p = &buf;
        auto spec = buf.spec();

        const auto i = rawSpecs.find(_cmdLine.raw->getValue());
        if (i == rawSpecs.end())
        {
            throw std::runtime_error("Cannot find the given raw format");
        }
        auto rawSpec = i->second;
        rawSpec.width = spec.width;
        rawSpec.height = spec.height;
        OIIO::ImageBuf tmp;
        if (spec.format != rawSpec.format ||
            spec.nchannels != rawSpec.nchannels)
        {
            spec = rawSpec;
            tmp = OIIO::ImageBuf(spec);
            OIIO::ImageBufAlgo::paste(
                tmp,
                0,
                0,
                0,
                0,
                buf);
            p = &tmp;
        }

        fwrite(
            p->localpixels(),
            spec.image_bytes(),
            1,
            stdout);
    }

    void App::_writeY4mHeader()
    {
        std::string s = "YUV4MPEG2 ";
        fwrite(s.c_str(), s.size(), 1, stdout);

        {
            std::stringstream ss;
            ss << "W" << _graph->getImageSize().x;
            s = ss.str();
        }
        fwrite(s.c_str(), s.size(), 1, stdout);

        {
            std::stringstream ss;
            ss << " H" << _graph->getImageSize().y;
            s = ss.str();
        }
        fwrite(s.c_str(), s.size(), 1, stdout);

        {
            const OTIO_NS::TimeRange timeRange = _timelineWrapper->getTimeRange();
            const auto r = ftk::toRational(timeRange.duration().rate());
            std::stringstream ss;
            ss << " F" << r.first << ":" << r.second;
            s = ss.str();
        }
        fwrite(s.c_str(), s.size(), 1, stdout);

        {
            std::stringstream ss;
            ss << " C" << _cmdLine.y4m->getValue();
            s = ss.str();
        }
        fwrite(s.c_str(), s.size(), 1, stdout);

        fwrite("\n", 1, 1, stdout);
    }

    void App::_writeY4mFrame(const OIIO::ImageBuf& buf)
    {
        std::string s = "FRAME\n";
        fwrite(s.c_str(), s.size(), 1, stdout);

        const OIIO::ImageBuf* p = &buf;
        auto spec = buf.spec();

        const auto i = y4mSpecs.find(_cmdLine.y4m->getValue());
        if (i == y4mSpecs.end())
        {
            throw std::runtime_error("Cannot find the given y4m format");
        }
        auto y4mSpec = i->second;
        y4mSpec.width = spec.width;
        y4mSpec.height = spec.height;
        OIIO::ImageBuf tmp;
        if (spec.format != y4mSpec.format ||
            spec.nchannels != y4mSpec.nchannels)
        {
            spec = y4mSpec;
            tmp = OIIO::ImageBuf(spec);
            OIIO::ImageBufAlgo::paste(
                tmp,
                0,
                0,
                0,
                0,
                buf);
            p = &tmp;
        }

        if (!_swsContext)
        {
            if ("422" == _cmdLine.y4m->getValue())
            {
                _avInputPixelFormat = AV_PIX_FMT_RGB24;
                _avOutputPixelFormat = AV_PIX_FMT_YUV422P;
            }
            else if ("444" == _cmdLine.y4m->getValue())
            {
                _avInputPixelFormat = AV_PIX_FMT_RGB24;
                _avOutputPixelFormat = AV_PIX_FMT_YUV444P;
            }
            else if ("444alpha" == _cmdLine.y4m->getValue())
            {
                _avInputPixelFormat = AV_PIX_FMT_RGBA;
                _avOutputPixelFormat = AV_PIX_FMT_YUVA444P;
            }
            else if ("444p16" == _cmdLine.y4m->getValue())
            {
                _avInputPixelFormat = AV_PIX_FMT_RGB48;
                _avOutputPixelFormat = AV_PIX_FMT_YUV444P16;
            }

            _avFrame = av_frame_alloc();
            _avFrame->width = spec.width;
            _avFrame->height = spec.height;
            _avFrame->format = _avInputPixelFormat;
            av_frame_get_buffer(_avFrame, 1);

            _avFrame2 = av_frame_alloc();
            _avFrame2->width = y4mSpec.width;
            _avFrame2->height = y4mSpec.height;
            _avFrame2->format = _avOutputPixelFormat;
            av_frame_get_buffer(_avFrame2, 1);

            _swsContext = sws_getContext(
                spec.width,
                spec.height,
                _avInputPixelFormat,
                y4mSpec.width,
                y4mSpec.height,
                _avOutputPixelFormat,
                SWS_FAST_BILINEAR,
                nullptr,
                nullptr,
                nullptr);
        }

        memcpy(
            _avFrame->data[0],
            p->localpixels(),
            av_image_get_buffer_size(_avInputPixelFormat, spec.width, spec.height, 1));
        sws_scale_frame(_swsContext, _avFrame2, _avFrame);

        if ("422" == _cmdLine.y4m->getValue())
        {
            fwrite(
                _avFrame2->data[0],
                _avFrame2->linesize[0] * y4mSpec.height,
                1,
                stdout);
            fwrite(
                _avFrame2->data[1],
                _avFrame2->linesize[1] * y4mSpec.height,
                1,
                stdout);
            fwrite(
                _avFrame2->data[2],
                _avFrame2->linesize[2] * y4mSpec.height,
                1,
                stdout);
        }
        else if ("444" == _cmdLine.y4m->getValue() || "444p16" == _cmdLine.y4m->getValue())
        {
            fwrite(
                _avFrame2->data[0],
                _avFrame2->linesize[0] * y4mSpec.height,
                1,
                stdout);
            fwrite(
                _avFrame2->data[1],
                _avFrame2->linesize[1] * y4mSpec.height,
                1,
                stdout);
            fwrite(
                _avFrame2->data[2],
                _avFrame2->linesize[2] * y4mSpec.height,
                1,
                stdout);
        }
        else if ("444alpha" == _cmdLine.y4m->getValue())
        {
            fwrite(
                _avFrame2->data[0],
                _avFrame2->linesize[0] * y4mSpec.height,
                1,
                stdout);
            fwrite(
                _avFrame2->data[1],
                _avFrame2->linesize[1] * y4mSpec.height,
                1,
                stdout);
            fwrite(
                _avFrame2->data[2],
                _avFrame2->linesize[2] * y4mSpec.height,
                1,
                stdout);
            fwrite(
                _avFrame2->data[3],
                _avFrame2->linesize[3] * y4mSpec.height,
                1,
                stdout);
        }
    }
}
