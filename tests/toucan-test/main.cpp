// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#if defined(toucan_VIEW)
#include <toucanViewTest/FilesModelTest.h>
#include <toucanViewTest/PlaybackModelTest.h>
#include <toucanViewTest/SelectionModelTest.h>
#include <toucanViewTest/ViewModelTest.h>
#include <toucanViewTest/WindowModelTest.h>
#endif // toucan_VIEW

#include <toucanRenderTest/CompTest.h>
#include <toucanRenderTest/ImageEffectTest.h>
#include <toucanRenderTest/ImageGraphTest.h>
#include <toucanRenderTest/PropertySetTest.h>
#include <toucanRenderTest/ReadTest.h>

#include <toucanRender/Util.h>

#if defined(toucan_VIEW)
#include <ftk/UI/Init.h>
#endif // toucan_VIEW
#include <ftk/Core/Context.h>

#include <iostream>

using namespace toucan;

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::cout << "Usage: toucan-test (path to test data)" << std::endl;
        return 1;
    }
    const std::filesystem::path path(argv[1]);

    auto context = ftk::Context::create();
#if defined(toucan_VIEW)
    ftk::uiInit(context);
#endif // toucan_VIEW

    auto host = std::make_shared<ImageEffectHost>(context, getOpenFXPluginPaths(argv[0]));

    compTest(path);
    propertySetTest();
    imageEffectTest();
    readTest(path);
    imageGraphTest(context, host, path);

#if defined(toucan_VIEW)
    filesModelTest(context, host, path);
    playbackModelTest(context, path);
    selectionModelTest(context, path);
    viewModelTest(context);
    windowModelTest(context);
#endif // toucan_VIEW
    
    return 0;
}
