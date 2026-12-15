// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the toucan project.

#include "ImageEffectTest.h"

#include <toucanRender/ImageEffect.h>

#include <OpenFX/ofxParam.h>

#include <cmath>
#include <stdexcept>
#include <string>

namespace toucan
{
    namespace
    {
        // Checked in release builds too.
        void check(bool value, const std::string& what)
        {
            if (!value)
            {
                throw std::runtime_error("imageEffectTest: " + what);
            }
        }

        bool near(double a, double b)
        {
            return std::fabs(a - b) < 1e-6;
        }
    }

    void imageEffectTest()
    {
        {
            // No keys: the value.
            ImageEffectParam p;
            p.type = kOfxParamTypeDouble;
            p.value = 2.0;
            check(near(getParamDoubles(p, 10.0).at(0), 2.0), "constant");
            check(near(getParamDerivative(p, 10.0).at(0), 0.0), "constant derivative");
            check(near(getParamIntegral(p, 0.0, 4.0).at(0), 8.0), "constant integral");
        }
        {
            // Linear, holding the end values outside the keys.
            ImageEffectParam p;
            p.type = kOfxParamTypeDouble;
            p.value = 0.0;
            p.keys = { { 0.0, 0.0 }, { 10.0, 10.0 }, { 20.0, 0.0 } };
            check(near(getParamDoubles(p, -5.0).at(0), 0.0), "linear before");
            check(near(getParamDoubles(p, 5.0).at(0), 5.0), "linear");
            check(near(getParamDoubles(p, 15.0).at(0), 5.0), "linear down");
            check(near(getParamDoubles(p, 25.0).at(0), 0.0), "linear after");
            check(near(getParamDerivative(p, 5.0).at(0), 1.0), "linear derivative");
            check(near(getParamIntegral(p, 0.0, 20.0).at(0), 100.0), "linear integral");
            check(near(getParamIntegral(p, 20.0, 0.0).at(0), -100.0), "reversed integral");
        }
        {
            // Smooth: through the keys, never past them.
            ImageEffectParam p;
            p.type = kOfxParamTypeDouble;
            p.interpolation = "smooth";
            p.keys = { { 0.0, 0.0 }, { 10.0, 10.0 }, { 20.0, 10.0 }, { 30.0, 0.0 } };
            check(near(getParamDoubles(p, 10.0).at(0), 10.0), "smooth at a key");
            for (double t = 0.0; t <= 30.0; t += 0.25)
            {
                const double v = getParamDoubles(p, t).at(0);
                check(v >= -1e-9 && v <= 10.0 + 1e-9, "smooth overshoot");
            }
            check(near(getParamDoubles(p, 15.0).at(0), 10.0), "smooth flat");
            // A cubic between keys, so Simpson's rule over [0, 10] is exact;
            // compare against a fine sum.
            double sum = 0.0;
            const int n = 100000;
            for (int i = 0; i < n; ++i)
            {
                sum += getParamDoubles(p, (i + 0.5) * 10.0 / n).at(0) * 10.0 / n;
            }
            check(std::fabs(getParamIntegral(p, 0.0, 10.0).at(0) - sum) < 1e-6, "smooth integral");
        }
        {
            // Each number of a 2D value moves on its own.
            ImageEffectParam p;
            p.type = kOfxParamTypeDouble2D;
            p.keys = {
                { 0.0, OTIO_NS::AnyVector{ 0.0, 100.0 } },
                { 10.0, OTIO_NS::AnyVector{ 10.0, 0.0 } } };
            const auto v = getParamDoubles(p, 5.0);
            check(2 == v.size() && near(v[0], 5.0) && near(v[1], 50.0), "2D");
        }
        {
            // Strings step, and the value is the key's own.
            ImageEffectParam p;
            p.type = kOfxParamTypeString;
            p.keys = { { 0.0, std::string("a") }, { 10.0, std::string("b") } };
            check(isParamStepped(p), "string steps");
            const std::any& a = getParamStepValue(p, 9.9);
            check(&a == &p.keys[0].second, "string value is the key's");
            check(std::any_cast<std::string>(getParamStepValue(p, 10.0)) == "b", "string at a key");
            check(std::any_cast<std::string>(getParamStepValue(p, -1.0)) == "a", "string before");
        }
        {
            // A step holds each value from its key.
            ImageEffectParam p;
            p.type = kOfxParamTypeDouble;
            p.interpolation = "step";
            p.keys = { { 0.0, 1.0 }, { 10.0, 3.0 } };
            check(near(getParamDoubles(p, 9.0).at(0), 1.0), "step");
            check(near(getParamIntegral(p, 0.0, 20.0).at(0), 40.0), "step integral");
        }
        {
            // The curves of a parametric parameter.
            check(near(evaluateMonotoneCubic({}, 0.3), 0.3), "identity curve");
            check(near(evaluateMonotoneCubic({ { 0.0, 1.0 }, { 1.0, 0.0 } }, 0.25), 0.75), "inverted curve");
        }
    }
}
