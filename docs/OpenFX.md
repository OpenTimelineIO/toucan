# OpenFX

Toucan renders OpenTimelineIO effects, transitions, and generators with
OpenFX image effect plugins.


## Plugins

Toucan loads `.ofx` plugins, in bundles or not, from these directories and
ten levels below them:
* The directory of the executable, and the directory two levels above it
(three on Windows).
* The standard OpenFX directory: `/Library/OFX/Plugins` on macOS,
`/usr/OFX/Plugins` on Linux, and
`C:\Program Files\Common Files\OFX\Plugins` on Windows.
* The directories in `OFX_PLUGIN_PATH`.

Messages from plugins go to the log. `toucan-render` prints errors and
warnings, such as plugins that fail to load and effects that no plugin
provides; with `-v` it prints the whole log.


## Effects

* An effect's `effect_name` is the plugin identifier, and its `metadata` gives
the parameter values by name.
* A transition's `transition_type` is the plugin identifier. Toucan animates
its `value` and `Transition` parameters from 0 to 1 over the transition.
* A generator reference's `generator_kind` is the plugin identifier, and its
`parameters` give the values.

A value is a number, a list of numbers, or a string. A parametric parameter
takes a list of curves, each a list of `[key, value]` points; a single curve
can be given as just its points. Between points a curve is a monotone cubic,
and with no points it is the identity.

The context comes from the inputs: a transition for two, a filter for one,
and a generator for none.

An effect renders at the time of what it belongs to: for an effect on a clip,
the time of its source range, before the clip's time warps.


## Keyframes

OpenTimelineIO has no keyframes yet, so Toucan reads them from its own
metadata on an effect. Each parameter keeps a plain value, which other
applications see as a constant:
```
"metadata": {
    "radius": 0.0,
    "toucan": {
        "keyframes": {
            "radius": {
                "interpolation": "smooth",
                "keys": [[0, 0.0], [4, 20.0], [8, 0.0]]
            }
        }
    }
}
```

* `keys`: `[time, value]` pairs, with values like the plain value. Times are
in the effect's frames, as above.
* `interpolation`: `linear` (the default), `smooth` (a monotone cubic, which
does not overshoot the keys), or `step`. Strings, choices, and booleans
always step.
* Before the first key and after the last, the value holds.


## Host

* Renders on the CPU, with no interface.
* One instance renders all of an effect's frames.
* A plugin whose render is fully thread safe, and that leaves frame threading
to the host, renders each frame in strips, one for each thread.
* Contexts: generator, filter, and transition.
* Pixel depths: 8-bit, 16-bit, half, and float. Components: RGBA, RGB, and
alpha. Images are converted to what the plugin asks for in its clip
preferences, and are not premultiplied.
* Temporal clip access: a plugin can read its inputs at other times. Those
images are cached, up to 512 MB, for the frames that follow.
* Suites: property, parameter, image effect, memory, multithread, message (V1
and V2), progress (V1 and V2), timeline, and parametric parameter.

Not supported: interacts and overlays, OpenGL and other GPU rendering, tiles
and multiple resolutions, plugins setting parameter values or keys, the
instance changed action, and color management.
