#pragma once

#include "mwworld/cellstore.hpp"
#include "mwworld/esmstore.hpp"
#include "mwworld/player.hpp"
#include "mwworld/worldmodel.hpp"

#include "mwrender/globalmap.hpp"
#include "mwrender/localmap.hpp"

#include "mwphysics/raycasting.hpp"

#include <components/misc/strings/conversion.hpp>

#include <osgDB/FileUtils>

#include <boost/program_options/variables_map.hpp>


namespace OMW
{
    class MapExtractor
    {

    public:
        enum MapExtractorExistingOptionsFlag
        {
            EXISTING_OPTION_WORLD_OUTPUT = 1,
            EXISTING_OPTION_LOCAL_OUTPUT = 1 << 1,
            EXISTING_OPTION_CLEAR_OUTPUT = 1 << 2,
            EXISTING_OPTION_ADVWMAP_OUTPUT = 1 << 3,
        };

        struct MapExtractorOptions
        {
            std::filesystem::path mWorldMapOutput;
            std::filesystem::path mTileMapOutput;
            std::filesystem::path mTempTileMapOutput;
            std::filesystem::path mLocalMapOutput;
            std::filesystem::path mAdvWMapModDir;
            std::string mOutputImageFormat;
            std::string mOutputImageOptions;
            int mTilemapDownscaleFactor;
            int mWorldMapPixelsPerCell;
            int mWorldMapBorder;
            int mLocalMapSize;
            int mMapDownscaleMode;
            // bool mOverwriteMaps;
            bool mClearTempData;
            bool mClearOutputDirs;
            bool mInteriorSingleImage;
            bool mRenderItems;

            unsigned int mExistingOptions = 0;

            MapExtractorOptions(boost::program_options::variables_map& programOptions)
            {
                if (programOptions.count("world-map-output"))
                {
                    mWorldMapOutput = std::filesystem::path(Misc::StringUtils::stringToU8String(programOptions["world-map-output"].as<std::string>()));
                    mExistingOptions |= MapExtractorExistingOptionsFlag::EXISTING_OPTION_WORLD_OUTPUT;
                }
                else
                    mWorldMapOutput = std::filesystem::path(u8"textures/advanced_world_map/custom");

                if (programOptions.count("local-map-output"))
                {
                    mLocalMapOutput = std::filesystem::path(Misc::StringUtils::stringToU8String(programOptions["local-map-output"].as<std::string>()));
                    mExistingOptions |= MapExtractorExistingOptionsFlag::EXISTING_OPTION_LOCAL_OUTPUT;
                }
                else
                    mLocalMapOutput = std::filesystem::path(u8"textures/advanced_world_map/local");

                mTileMapOutput = mWorldMapOutput / u8"tilemap";
                mTempTileMapOutput = mTileMapOutput / u8"temp";

                if (programOptions.count("clear-output-dirs"))
                {
                    mClearOutputDirs = programOptions["clear-output-dirs"].as<bool>();
                    mExistingOptions |= MapExtractorExistingOptionsFlag::EXISTING_OPTION_CLEAR_OUTPUT;
                }
                else
                    mClearOutputDirs = false;

                mOutputImageFormat = programOptions.count("output-image-format") ? programOptions["output-image-format"].as<std::string>() : "dds";
                std::transform(mOutputImageFormat.begin(), mOutputImageFormat.end(), mOutputImageFormat.begin(), ::tolower);

                mOutputImageOptions = programOptions["output-image-options"].as<std::string>();

                mTilemapDownscaleFactor = std::bit_ceil(static_cast<unsigned int>((std::clamp(programOptions["tilemap-downscale-factor"].as<int>(), 0, 128))));
                mWorldMapPixelsPerCell = std::bit_ceil(static_cast<unsigned int>((std::clamp(programOptions["world-map-pixelsPerCell"].as<int>(), 1, 64))));
                mWorldMapBorder = programOptions["world-map-border"].as<int>();
                mLocalMapSize = std::bit_ceil(static_cast<unsigned int>((std::clamp(programOptions["local-map-size"].as<int>(), 8, 8192))));
                mMapDownscaleMode = programOptions["map-downscale-mode"].as<int>();
                // mOverwriteMaps = programOptions["overwrite-maps"].as<bool>();
                // mClearTempData = programOptions["clear-temp-data"].as<bool>();
                mInteriorSingleImage = programOptions["interior-single-image"].as<bool>();
                mRenderItems = programOptions["render-game-items"].as<bool>();
            }
        };


        MapExtractor(MWRender::LocalMap* localMap, MWRender::GlobalMap* globalMap);

        void start();
        void stop();

        void onFrame();

        void requestLocalMap(MWWorld::CellStore* cell);

        void requestTilemap();

        bool initAdvWMapPath();

        void setOptions(MapExtractorOptions* options)
        {
            mOptions = options;
            mOSGoptions = new osgDB::Options(mOptions->mOutputImageOptions);
        }

        MapExtractorOptions* getOptions()
        {
            return mOptions;
        }

    private:
        MapExtractorOptions* mOptions;
        bool mEnabled;
        bool mRequested;
        bool mWorldRequested;
        bool mTilemapRequested;
        bool mDone;
        int mIterations;
        int mWaitFrames;
        bool mUsesAdvWMapPath;
        bool mAverageDownscale;

        osg::ref_ptr<osgDB::Options> mOSGoptions;

        MWRender::LocalMap* mLocalMap;
        MWRender::GlobalMap* mGlobalMap;

        MWWorld::CellStore* mCell;

        bool writeImage(const osg::Image* image, std::filesystem::path& path);

        void saveWorldMapTexture();
        void saveWorldMapTextureBlocks(const osg::ref_ptr<osg::Image>& fullImage, const std::filesystem::path& dir,
            const int pixelsPerCell, std::list<std::string>* fileNames);
        void drawWorldMapTextureOutline();
        void saveWorldMapInfo(const std::filesystem::path& dir, std::list<std::string>* fileNames, int pixelsPerCell);
        void buildAndSaveTilemapTexture();
        bool saveCellTexture(MWWorld::CellStore* cell);
        unsigned char getHeightAdjustedAlpha(float x, float y, const MWPhysics::RayCastingInterface* rayCasting,
            float padding, float step);
        void saveGlobalCellPreviewMap(MWWorld::CellStore* cell, osg::Image* image, const unsigned int factor);
        bool saveGlobalCellTexture(MWWorld::CellStore* cell);
        void saveLocalCellDirInfo();
        void saveLocalCellInfo(MWWorld::CellStore* cell, std::string& cellId, const int segmentsX, const int segmentsY);
        bool saveLocalCellTexture(MWWorld::CellStore* cell);
    };
}
