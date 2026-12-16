#include "mapExtractor.hpp"

#include <components/debug/debuglog.hpp>

#include <osg/ComputeBoundsVisitor>
#include <osg/Fog>
#include <osg/PolygonMode>
#include <osg/Texture2D>

#include <osgDB/ReadFile>
#include <osgDB/WriteFile>

#include "mwbase/environment.hpp"
#include "mwbase/luamanager.hpp"
#include "mwbase/world.hpp"
#include "mwphysics/raycasting.hpp"


void clearDirectory(const std::filesystem::path& dir)
{
    if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir))
        return;

    for (const auto& entry : std::filesystem::directory_iterator(dir))
    {
        if (entry.is_regular_file())
        {
            std::string ext = entry.path().extension().string();
            if (ext == ".png" || ext == ".yaml")
            {
                std::filesystem::remove(entry.path());
            }
        }
    }
}


namespace OMW
{
    MapExtractor::MapExtractor(MWRender::LocalMap* localMap, MWRender::GlobalMap* globalMap)
        : mLocalMap(localMap)
        , mGlobalMap(globalMap)
        , mEnabled(false)
        , mRequested(false)
        , mDone(false)
        , mCell(nullptr)
        , mWaitFrames(0)
        , mIterations(0)
        , mOSGoptions(new osgDB::Options("PNG_COMPRESSION 1"))
    {}


    void MapExtractor::start()
    {
        std::filesystem::create_directories(mOptions->mLocalMapOutput);
        std::filesystem::create_directories(mOptions->mWorldMapOutput);
        std::filesystem::create_directories(mOptions->mTileMapOutput);
        std::filesystem::create_directories(mOptions->mTempTileMapOutput);
        mLocalMap->setMapResolution(mOptions->mLocalMapSize);

        if (mOptions->mClearOutputDirs)
        {
            clearDirectory(mOptions->mLocalMapOutput);
            clearDirectory(mOptions->mWorldMapOutput);
            clearDirectory(mOptions->mTileMapOutput);
            clearDirectory(mOptions->mTempTileMapOutput);
        }

        mEnabled = true;
        mWaitFrames = 0;
    }


    void MapExtractor::stop()
    {
        mEnabled = false;
        mWaitFrames = 0;
    }


    void MapExtractor::requestLocalMap(MWWorld::CellStore* cell)
    {
        if (!mEnabled)
            return;

        mCell = cell;
        mWaitFrames = 0;
        mIterations = 0;
        mRequested = true;
        mDone = false;
    }


    unsigned char MapExtractor::getHeightAdjustedAlpha(float x, float y, const MWPhysics::RayCastingInterface* rayCasting,
        float padding, float step)
    {
        const float topLimit = 20000.f;
        const float bottomLimit = -2000.f;
        constexpr int mask = MWPhysics::CollisionType_World | MWPhysics::CollisionType_HeightMap | MWPhysics::CollisionType_Door;

        unsigned char a = 0;
        const float limit = step * 2;
        for (float rx = padding; rx < limit; rx = rx + step)
        {
            for (float ry = padding; ry < limit; ry = ry + step)
            {
                const float worldX = x + rx;
                const float worldY = y + ry;

                const MWPhysics::RayCastingResult rayRes = rayCasting->castRay(
                    osg::Vec3f(worldX, worldY, topLimit), osg::Vec3f(worldX, worldY, bottomLimit), mask);

                float z = rayRes.mHit ? rayRes.mHitPos.z() : bottomLimit;
                if (z < 0.f)
                {
                    a = std::max(a, static_cast<unsigned char>(std::clamp(255.f * (1.f + z / 1024.f), 0.f, 255.f)));
                }
                else
                {
                    return 255;
                }
            }
        }
        return a;
    }


    void MapExtractor::saveGlobalCellPreviewMap(MWWorld::CellStore* cell, osg::Image* image, const unsigned int factor = 8)
    {
        auto cellCommon = cell->getCell();
        auto gridX = cellCommon->getGridX();
        auto gridY = cellCommon->getGridY();
        const int origImageSize = image->s();
        const int imageSize = origImageSize / factor;

        osg::ref_ptr<osg::Image> previewImage = new osg::Image();
        previewImage->allocateImage(imageSize, imageSize, 1, GL_RGBA, GL_UNSIGNED_BYTE);

        const auto rayCasting = MWBase::Environment::get().getWorld()->getRayCasting();

        const float cellSize = static_cast<float>(Constants::CellSizeInUnits);
        const float pxToWorld = cellSize / imageSize;
        const float step = cellSize / static_cast<float>(imageSize * 2);
        const float padding = step / 2.f;
        const float xOffset = static_cast<float>(gridX) * cellSize;
        const float yOffset = static_cast<float>(gridY) * cellSize;

        for (int imX = 0; imX < imageSize; imX++)
        {
            for (int imY = 0; imY < imageSize; imY++)
            {
                unsigned char r = 0, g = 0, b = 0;
                unsigned char a = 0;
    
                const int sx = imX * factor;
                const int sy = imY * factor;
                for (unsigned int px = sx; px < sx + factor; px++)
                {
                    for (unsigned int py = sy; py < sy + factor; py++)
                    {
                        auto p = image->data(px, py);

                        r = (r + p[0]) / 2;
                        g = (g + p[1]) / 2;
                        b = (b + p[2]) / 2;
                    }
                }

                const float xPos = xOffset + imX * pxToWorld;
                const float yPos = yOffset + imY * pxToWorld;
                a = getHeightAdjustedAlpha(xPos, yPos, rayCasting, padding, step);
                
                unsigned char* px = previewImage->data(imX, imY);
                px[0] = r;
                px[1] = g;
                px[2] = b;
                px[3] = a;
            }
        }

        std::ostringstream filename;
        filename << "p(" << gridX << "," << gridY << ").png";
        osgDB::writeImageFile(*previewImage,
            (mOptions->mTempTileMapOutput / Misc::StringUtils::stringToU8String(filename.str())).string(), mOSGoptions.get());
    }


    bool MapExtractor::saveGlobalCellTexture(MWWorld::CellStore* cell)
    {
        auto cellCommon = cell->getCell();
        auto gridX = cellCommon->getGridX();
        auto gridY = cellCommon->getGridY();

        osg::Image* image = mLocalMap->getMapImage(gridX, gridY);
        if (image == nullptr)
            return false;

        std::ostringstream filename;
        filename << "(" << gridX << "," << gridY << ").png";
        osgDB::writeImageFile(*image,
            (mOptions->mLocalMapOutput / Misc::StringUtils::stringToU8String(filename.str())).string(), mOSGoptions.get());

        if (mOptions->mTilemapDownscaleFactor > 0)
            saveGlobalCellPreviewMap(cell, image, mOptions->mTilemapDownscaleFactor);

        return true;
    }


    void MapExtractor::saveLocalCellInfo(MWWorld::CellStore* cell, std::string& cellId, const int segmentsX, const int segmentsY)
    {
        std::filesystem::path path = mOptions->mLocalMapOutput / (Misc::StringUtils::stringToU8String(cellId) + u8".yaml");
        std::ofstream file(path);

        if (!file)
            return;

        auto boundingBox = mLocalMap->getBoundingBox();
        auto center = mLocalMap->getCenter();
        auto northAngle = mLocalMap->getNorthAngle();
        auto scale = mLocalMap->getCellImageScale();

        const int segmentSize = mOptions->mLocalMapSize;
        const float cellSize = static_cast<float>(Constants::CellSizeInUnits);
        const float downscaledCellSize = cellSize / scale;
        
        osg::Vec2f toOrigin(0.0f - center.x(), 0.0f - center.y());
        float rotatedX = toOrigin.x() * std::cos(northAngle) - toOrigin.y() * std::sin(northAngle) + center.x();
        float rotatedY = toOrigin.x() * std::sin(northAngle) + toOrigin.y() * std::cos(northAngle) + center.y();
        float oX = (rotatedX - boundingBox.xMin()) / downscaledCellSize * static_cast<float>(segmentSize);
        float oY = (rotatedY - boundingBox.yMin()) / downscaledCellSize * static_cast<float>(segmentSize);

        auto padding = Constants::InteriorMapPadding;

        file << "v: 2\n";
        file << "nA: " << northAngle << "\n";
        file << "oX: " << oX << "\n";
        file << "oY: " << oY << "\n";
        file << "wT: " << segmentsX << "\n";
        file << "hT: " << segmentsY << "\n";
        file << "tSc: " << scale << "\n";
        file << "tS: " << segmentSize << "\n";
        file << "hA: " << "true" << "\n";
        file << "mBnds:\n";
        file << "  min: [" << boundingBox.xMin() + padding << ", " << boundingBox.yMin() + padding << ", " << boundingBox.zMin() << "]\n";
        file << "  max: [" << boundingBox.xMax() - padding << ", " << boundingBox.yMax() - padding << ", " << boundingBox.zMax() << "]\n";

        file.close();
    }


    std::string getInteriorCellId(MWWorld::CellStore* cell)
    {
        auto cellCommon = cell->getCell();
        auto cellId = Misc::StringUtils::lowerCase(cellCommon->getId().toString());

        int limit = 50;
        const std::string filter = "/\\:*?\"<>|";
        for(size_t i = cellId.find_first_of(filter); i != std::string::npos && --limit > 0; i = cellId.find_first_of(filter))
            cellId.erase(i, 1);
        if (limit == 0)
            cellId = "_undefined_cell_";

        return cellId;
    }


    bool MapExtractor::saveLocalCellTexture(MWWorld::CellStore* cell)
    {
        auto cellId = getInteriorCellId(cell);

        auto grid = mLocalMap->getInteriorGrid();

        const int alphaThreshold = 48;
        const int segmentSize = mOptions->mLocalMapSize;
        const int segmentsX = grid.right + grid.left + 1;
        const int segmentsY = grid.bottom + grid.top + 1;
        const int fullWidth = segmentsX * segmentSize;
        const int fullHeight = segmentsY * segmentSize;

        osg::ref_ptr<osg::Image> fullImage = nullptr;
        unsigned char* fdata = nullptr;
        if (mOptions->mInteriorSingleImage)
        {
            fullImage = new osg::Image();
            fullImage->allocateImage(fullWidth, fullHeight, 1, GL_RGBA, GL_UNSIGNED_BYTE);
            if (!fullImage->isDataContiguous())
            {
                Log(Debug::Error) << "Cell image data is not contiguous.";
                return false;
            }
            fdata = fullImage->data();
            memset(fdata, 0, fullWidth * fullHeight * 4);
        }

        for (int x = grid.left + 1; x < grid.right; x++)
        {
            for (int y = grid.top + 1; y < grid.bottom; y++)
            {
                auto image = mLocalMap->getMapImage(x, y);
                if (image == nullptr)
                    continue;

                if (!image->isDataContiguous())
                {
                    Log(Debug::Error) << "Cell image data is not contiguous.";
                    return false;
                }

                int sx = x * segmentSize;
                int sy = y * segmentSize;
                bool hasOpaque = false;

                for (int px = 0; px < segmentSize; px++)
                {
                    for (int py = 0; py < segmentSize; py++)
                    {
                        unsigned char* imPx = image->data(px, py);

                        unsigned char r = imPx[0];
                        unsigned char g = imPx[1];
                        unsigned char b = imPx[2];
                        unsigned char a = imPx[3];

                        // remove background with water
                        if (a > alphaThreshold)
                        {
                            a = 255;
                            hasOpaque = true;
                        }
                        else
                        {
                            r = g = b = 0;
                            a = 0;
                        }

                        if (fdata != nullptr)
                        {
                            int dx = sx + px;
                            int dy = sy + py;

                            unsigned char* dp = fdata + (dy * fullWidth + dx) * 4;
                            dp[0] = r;
                            dp[1] = g;
                            dp[2] = b;
                            dp[3] = a;
                        }
                        else
                        {
                            imPx[0] = r;
                            imPx[1] = g;
                            imPx[2] = b;
                            imPx[3] = a;
                        }
                    }
                }

                if (fdata == nullptr && hasOpaque)
                {
                    std::ostringstream postfix;
                    postfix << " [" << x << "," << y << "].png";
                    std::u8string filename = Misc::StringUtils::stringToU8String(cellId) + Misc::StringUtils::stringToU8String(postfix.str());
                    osgDB::writeImageFile(*image, (mOptions->mLocalMapOutput / std::filesystem::u8path(filename)).string(), mOSGoptions.get());
                }
            }
        }

        if (fullImage != nullptr)
        {
            std::u8string filename = Misc::StringUtils::stringToU8String(cellId) + u8".png";
            osgDB::writeImageFile(*fullImage, (mOptions->mLocalMapOutput / std::filesystem::u8path(filename)).string(), mOSGoptions.get());
        }

        saveLocalCellInfo(cell, cellId, segmentsX, segmentsY);

        return true;
    }


    bool MapExtractor::saveCellTexture(MWWorld::CellStore* cell)
    {
        if (!mEnabled)
            return false;

        auto isExterior = cell->isExterior();

        bool finished = false;

        if (isExterior)
        {
            finished = saveGlobalCellTexture(cell);
        }
        else
        {
            finished = saveLocalCellTexture(cell);
        }

        if (finished)
        {
            mLocalMap->removeCell(cell);
            mLocalMap->cleanupCameras();
            mLocalMap->clear();
        }

        mIterations++;

        return finished;
    }


    void MapExtractor::onFrame()
    {
        if (!mEnabled || mDone)
            return;

        if (mRequested)
        {
            mRequested = false;
            mIterations = 0;
            if (mLocalMap->requestMap(mCell))
            {
                mWaitFrames = 2;
                return;
            }
            else
            {
                mDone = true;
                MWBase::Environment::get().getLuaManager()->mapExtracted(*mCell);
                return;
            }
        }

        if (mWaitFrames > 0)
        {
            mWaitFrames--;
            return;
        }

        if (saveCellTexture(mCell) || ++mIterations > 10)
        {
            mDone = true;
            MWBase::Environment::get().getLuaManager()->mapExtracted(*mCell);
        }
    }
}
