Morrowind Map Extractor
======

A fork of OpenMW 0.52 that extracts and saves map images.

It was created for the [Advanced World Map](https://www.nexusmods.com/morrowind/mods/57881) mod, but it can also be used on its own.

## Features

* **World map** with up to 64x64 pixels per game cell (32 by default, set with `--world-map-pixelsPerCell`, which must be a power of 2) and transparent water.
* **Local maps** at any power-of-2 resolution (`--local-map-size`, 256 by default).
* **Tilemap world map** with water transparency, assembled from the local maps (`--tilemap-downscale-factor`, relative to the local map size; the default of 256 / 4 gives 64x64 pixels per cell).

## Notes

* Extracting maps from vanilla Morrowind with the official expansions takes less than 2 minutes.
* This fork does not load Lua mods or post-processing shaders, and does not run startup scripts.
* Landmass borders on the world map (areas above water level 0) are outlined with a 2-pixel line by default (`--world-map-border`).
* Interior maps are split into `local-map-size` blocks by default, but can be saved as a single image file per map with `--interior-single-image`.
* In-game items are not rendered on maps by default (unlike vanilla OpenMW), but can be re-enabled with `--render-game-items`.
* Output directories can be set with `--world-map-output` and `--local-map-output` (defaults: `textures/advanced_world_map/custom` and `textures/advanced_world_map/local`, relative to the launch directory or the Advanced World Map mod directory).
* The image format can be set with `--output-image-format` (only formats supported by OSG are available) and encoder options with `--output-image-options`, for example `--output-image-format "png" --output-image-options "PNG_COMPRESSION 5"`; images are saved as DDS with BC1 or BC3 compression by default.

## Usage

1. Select the desired content files in the original OpenMW launcher.
2. Run this fork's `openmw` executable, with or without command line options.
3. Follow the prompts, if any appear.


Command line options
--------------------

    Syntax: openmw <options>
    Allowed options:
      --world-map-output arg                directory to save world map texture
                                            (default: textures/advanced_world_map/custom)
      --local-map-output arg                directory to save local map textures
                                            (default: textures/advanced_world_map/local)
      --output-image-format arg             image format for saved map textures (for
                                            example: "png", "dds"; requires an
                                            available OSG writer plugin; default:
                                            "dds")
      --output-image-options arg            option string passed to osgDB::Options
                                            when saving map textures
      --clear-output-dirs [=arg(=1)]        clear output directories before starting
      --tilemap-downscale-factor arg (=4)   downscale factor for tilemap generation
                                            (must be power of 2, default: 4, 0 -
                                            disabled)
      --world-map-pixelsPerCell arg (=32)   pixel size for one cell on the world map
                                            texture. [1-64]. Default: 32
      --map-downscale-mode arg (=0)         pixel sampling mode for world and tile map
                                            downscaling (0 - single source pixel, 1 -
                                            average area color). Default: 0
      --world-map-border arg (=2)           border size around territories above 0
                                            on the world map texture. 0 - disabled.
                                            Default: 2
      --local-map-size arg (=256)           size of local map images in pixels.
                                            Default: 256
      --interior-single-image [=arg(=1)] (=0)
                                            save each interior map as a single image
                                            instead of splitting it into
                                            local-map-size chunks
      --render-game-items [=arg(=1)] (=0)   render in-game items on maps, as in
                                            vanilla OpenMW (disabled by default)
      --framerate-limit arg (=0)            framerate limit
