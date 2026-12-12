#pragma once

#include "mwworld/cellstore.hpp"
#include "mwworld/esmstore.hpp"
#include "mwworld/player.hpp"
#include "mwworld/worldmodel.hpp"

#include "mwrender/globalmap.hpp"
#include "mwrender/localmap.hpp"

#include "mwphysics/raycasting.hpp"

#include <osgDB/FileUtils>


namespace OMW
{
    class MapExtractor
    {

    public:
        MapExtractor(MWRender::LocalMap* localMap, MWRender::GlobalMap* globalMap);

        void start();
        void stop();

        void onFrame();

        void requestLocalMap(MWWorld::CellStore* cell);

    private:
        bool mEnabled;
        bool mRequested;
        bool mDone;
        int mIterations;
        int mWaitFrames;

        osg::ref_ptr<osgDB::Options> mOSGoptions;

        MWRender::LocalMap* mLocalMap;
        MWRender::GlobalMap* mGlobalMap;

        MWWorld::CellStore* mCell;

        bool saveCellTexture(MWWorld::CellStore* cell);
        unsigned char getHeightAdjustedAlpha(int gridX, int gridY, const MWPhysics::RayCastingInterface* rayCasting,
            int mask, float cellSize, float padding, float step, float topLimit, float bottomLimit);
        void saveGlobalCellPreviewMap(MWWorld::CellStore* cell, osg::Image* image, const unsigned int factor);
        bool saveGlobalCellTexture(MWWorld::CellStore* cell);
        void saveLocalCellInfo(MWWorld::CellStore* cell, std::string& cellId, const int segmentsX, const int segmentsY);
        bool saveLocalCellTexture(MWWorld::CellStore* cell);
    };
}
