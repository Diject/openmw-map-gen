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

#include "dds/savedds.hpp"


void clearDirectory(const std::filesystem::path& dir, std::string& ext)
{
    if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir))
        return;

    for (const auto& entry : std::filesystem::directory_iterator(dir))
    {
        if (entry.is_regular_file())
        {
            std::string fext = entry.path().extension().string();
            if (fext == ".png" || fext == ".dds" || fext == ".yaml" || fext == ext)
            {
                std::filesystem::remove(entry.path());
            }
        }
    }
}

inline void fillImageBlock(const osg::ref_ptr<osg::Image>& image, const unsigned char* colorArr, int sx, int ex, int sy, int ey)
{
    for (int i = sx; i < ex; i++)
    {
        for (int j = sy; j < ey; j++)
        {
            unsigned char* px = image->data(i, j);
            memcpy(px, colorArr, 4 * sizeof(unsigned char));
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
        , mWorldRequested(false)
        , mTilemapRequested(false)
        , mCell(nullptr)
        , mWaitFrames(0)
        , mIterations(0)
        , mUsesAdvWMapPath(false)
        , mAverageDownscale(false)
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
            clearDirectory(mOptions->mLocalMapOutput, mOptions->mOutputImageFormat);
            clearDirectory(mOptions->mWorldMapOutput, mOptions->mOutputImageFormat);
            clearDirectory(mOptions->mTileMapOutput, mOptions->mOutputImageFormat);
            clearDirectory(mOptions->mTempTileMapOutput, mOptions->mOutputImageFormat);
        }

        saveLocalCellDirInfo();

        mAverageDownscale = mOptions->mMapDownscaleMode == 1;

        mGlobalMap->buildImage(64 / mOptions->mWorldMapPixelsPerCell, mAverageDownscale);
        mWorldRequested = true;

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


    void MapExtractor::requestTilemap()
    {
        mTilemapRequested = true;
    }


    bool MapExtractor::initAdvWMapPath()
    {
        if (!(mOptions->mExistingOptions & OMW::MapExtractor::EXISTING_OPTION_ADVWMAP_OUTPUT) ||
                mUsesAdvWMapPath)
            return false;

        mOptions->mWorldMapOutput = mOptions->mAdvWMapModDir / mOptions->mWorldMapOutput;
        mOptions->mTileMapOutput = mOptions->mAdvWMapModDir / mOptions->mTileMapOutput;
        mOptions->mTempTileMapOutput = mOptions->mAdvWMapModDir / mOptions->mTempTileMapOutput;
        mOptions->mLocalMapOutput = mOptions->mAdvWMapModDir / mOptions->mLocalMapOutput;

        mUsesAdvWMapPath = true;

        return true;
    }


    bool MapExtractor::writeImage(const osg::Image* image, std::filesystem::path& path)
    {
        if (mOptions->mOutputImageFormat == "dds")
        {
            return dds::savedds(path, image->data(), image->s(), image->t(), image->getPixelFormat() == GL_RGB ? 24 : 32);
        }
        else
        {
            return osgDB::writeImageFile(*image, path.string(), mOSGoptions.get());
        }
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
        const int div = factor * factor;

        for (int imX = 0; imX < imageSize; imX++)
        {
            for (int imY = 0; imY < imageSize; imY++)
            {
                unsigned char r, g, b;
                unsigned char a = 0;

                const int sx = imX * factor;
                const int sy = imY * factor;

                if (mAverageDownscale)
                {
                    int sumR = 0, sumG = 0, sumB = 0;
                    for (unsigned int px = sx; px < sx + factor; px++)
                    {
                        for (unsigned int py = sy; py < sy + factor; py++)
                        {
                            auto p = image->data(px, py);

                            sumR += p[0];
                            sumG += p[1];
                            sumB += p[2];
                        }
                    }

                    r = static_cast<unsigned char>(std::clamp(sumR / div, 0, 255));
                    g = static_cast<unsigned char>(std::clamp(sumG / div, 0, 255));
                    b = static_cast<unsigned char>(std::clamp(sumB / div, 0, 255));
                }
                else
                {
                    auto p = image->data(sx, sy);
                    r = p[0];
                    g = p[1];
                    b = p[2];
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
            (mOptions->mTempTileMapOutput / Misc::StringUtils::stringToU8String(filename.str())).string(), new osgDB::Options("PNG_COMPRESSION 1"));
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
        filename << "(" << gridX << "," << gridY << ")." << mOptions->mOutputImageFormat;
        auto path = mOptions->mLocalMapOutput / Misc::StringUtils::stringToU8String(filename.str());
        if (!writeImage(image, path))
        {
            Log(Debug::Error) << "Failed to save \"" << path.string() << "\"";
        }

        if (mOptions->mTilemapDownscaleFactor > 0)
            saveGlobalCellPreviewMap(cell, image, mOptions->mTilemapDownscaleFactor);

        return true;
    }


    void MapExtractor::saveLocalCellDirInfo()
    {
        std::filesystem::path path = mOptions->mLocalMapOutput / u8"tInfo.yaml";
        std::ofstream file(path);

        file << "ext: \"." << mOptions->mOutputImageFormat << "\"";

        file.close();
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

        file << "v: " << (mOptions->mInteriorSingleImage ? 2 : 1) << "\n";
        file << "nA: " << northAngle << "\n";
        file << "oX: " << oX << "\n";
        file << "oY: " << oY << "\n";
        file << (mOptions->mInteriorSingleImage ? "wT: " : "width: ") << segmentsX << "\n";
        file << (mOptions->mInteriorSingleImage ? "hT: " : "height: ") << segmentsY << "\n";
        file << "tSc: " << scale << "\n";
        file << "tS: " << segmentSize << "\n";
        file << "hA: " << "true" << "\n";
        file << "ext: \"." << mOptions->mOutputImageFormat << "\"\n";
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

                [&]() {
                    for (int px = 0; px < segmentSize; px++)
                    {
                        for (int py = 0; py < segmentSize; py++)
                        {
                            unsigned char* imPx = image->data(px, py);

                            unsigned char r = imPx[0];
                            unsigned char g = imPx[1];
                            unsigned char b = imPx[2];
                            unsigned char a = imPx[3];

                            if (a > alphaThreshold)
                            {
                                hasOpaque = true;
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
                            else if (hasOpaque)
                            {
                                return;
                            }
                        }
                    }
                }();

                if (fdata == nullptr && hasOpaque)
                {
                    std::ostringstream postfix;
                    postfix << " [" << x << "," << y << "]." << mOptions->mOutputImageFormat;
                    std::u8string filename = Misc::StringUtils::stringToU8String(cellId) + Misc::StringUtils::stringToU8String(postfix.str());
                    auto path = mOptions->mLocalMapOutput / std::filesystem::path(filename);
                    if (!writeImage(image, path))
                    {
                        Log(Debug::Error) << "Failed to save \"" << path.string() << "\"";
                    }
                }
            }
        }

        if (fullImage != nullptr)
        {
            std::u8string filename = Misc::StringUtils::stringToU8String(cellId) + u8"." +
                Misc::StringUtils::stringToU8String(mOptions->mOutputImageFormat);
            auto path = mOptions->mLocalMapOutput / std::filesystem::path(filename);
            if (!writeImage(fullImage.get(), path))
            {
                Log(Debug::Error) << "Failed to save \"" << path.string() << "\"";
            }
        }

        saveLocalCellInfo(cell, cellId, segmentsX, segmentsY);

        return true;
    }


    void MapExtractor::drawWorldMapTextureOutline()
    {
        const int width = mGlobalMap->mWidth;
        const int height = mGlobalMap->mHeight;
        const int size = mOptions->mWorldMapBorder;
        const int halfSize = size / 2;
        const int halfSizeL = (size - 1) / 2;
        const auto borderColor = mGlobalMap->mOutlineColor;
        unsigned char borderColorArr[4] = {
            static_cast<unsigned char>(borderColor.r() * 255),
            static_cast<unsigned char>(borderColor.g() * 255),
            static_cast<unsigned char>(borderColor.b() * 255),
            255
        };
        const auto image = mGlobalMap->mImage;
        const auto alphaImage = mGlobalMap->mAlphaImage; 

        for (int y = 1; y < height - 1; y++)
        {
            for (int x = 1; x < width - 1; x++)
            {
                unsigned char* ap = alphaImage->data(x, y);

                if (*ap != 0)
                {
                    unsigned char* apb = alphaImage->data(x, y - 1);
                    if (*apb == 0)
                    {
                        int sx = x - halfSize;
                        int ex = sx + size;
                        int sy = y - halfSizeL - 1;
                        int ey = sy + size;
                        fillImageBlock(image, borderColorArr, sx, ex, sy, ey);
                    }

                    unsigned char* apt = alphaImage->data(x, y + 1);
                    if (*apt == 0)
                    {
                        int sx = x - halfSizeL;
                        int ex = sx + size;
                        int sy = y - halfSize + 1;
                        int ey = sy + size;
                        fillImageBlock(image, borderColorArr, sx, ex, sy, ey);
                    }

                    unsigned char* apl = alphaImage->data(x - 1, y);
                    if (*apl == 0)
                    {
                        int sx = x - halfSizeL - 1;
                        int ex = sx + size;
                        int sy = y - halfSize;
                        int ey = sy + size;
                        fillImageBlock(image, borderColorArr, sx, ex, sy, ey);
                    }

                    unsigned char* apr = alphaImage->data(x + 1, y);
                    if (*apr == 0)
                    {
                        int sx = x - halfSize + 1;
                        int ex = sx + size;
                        int sy = y - halfSizeL;
                        int ey = sy + size;
                        fillImageBlock(image, borderColorArr, sx, ex, sy, ey);
                    }
                }
            }
        }
    }


    void MapExtractor::saveWorldMapTextureBlocks(const osg::ref_ptr<osg::Image>& fullImage, const std::filesystem::path& dir,
        const int pixelsPerCell, std::list<std::string>* fileNames)
    {
        const int fullImageWidth = fullImage->s();
        const int fullImageHeight = fullImage->t();
        const int blockSize = 16;
        const int blockImageSize = pixelsPerCell * blockSize;

        const auto waterColor = mGlobalMap->mWaterColor;
        unsigned char waterColorArr[4] = {
            static_cast<unsigned char>(waterColor.r() * 255),
            static_cast<unsigned char>(waterColor.g() * 255),
            static_cast<unsigned char>(waterColor.b() * 255),
            0
        };

        auto getBlockPos = [](int p) -> int {
            return p < 0 ? (p + 1) / blockSize - 1 : p / blockSize;
        };

        const int minX = mGlobalMap->mMinX;
        const int minY = mGlobalMap->mMinY;
        const int maxX = mGlobalMap->mMaxX;
        const int maxY = mGlobalMap->mMaxY;

        const int minBlockX = getBlockPos(minX); 
        const int minBlockY = getBlockPos(minY); 
        const int maxBlockX = getBlockPos(maxX); 
        const int maxBlockY = getBlockPos(maxY);
        
        for (int blX = minBlockX; blX <= maxBlockX; blX++)
        {
            for (int blY = minBlockY; blY <= maxBlockY; blY++)
            {
                const int cellStartX = blX * 16;
                const int cellStartY = blY * 16;

                const int startX = (cellStartX - minX) * pixelsPerCell;
                const int startY = (cellStartY - minY) * pixelsPerCell;

                const int imStartX = std::max(0, startX);
                const int imStartY = std::max(0, startY);
                const int imEndX = std::min(fullImageWidth, startX + blockImageSize) - 1;
                const int imEndY = std::min(fullImageHeight, startY + blockImageSize) - 1;

                auto hasOpaque = [=](const osg::ref_ptr<osg::Image>& image) -> bool {
                    for (int px = imStartX; px <= imEndX; px++)
                    {
                        for (int py = imStartY; py <= imEndY; py++)
                        {
                            unsigned char* p = image->data(px, py);
                            if (p[3] != 0)
                                return true;
                        }
                    }
                    return false;
                };
                

                if (hasOpaque(fullImage))
                {
                    osg::ref_ptr<osg::Image> blImage = new osg::Image();
                    blImage->allocateImage(blockImageSize, blockImageSize, 1, GL_RGBA, GL_UNSIGNED_BYTE);

                    fillImageBlock(blImage, waterColorArr, 0, blockImageSize, 0, blockImageSize);

                    for (int px = imStartX; px <= imEndX; px++)
                    {
                        for (int py = imStartY; py <= imEndY; py++)
                        {
                            const int bx = px - startX;
                            const int by = py - startY;
        
                            if (bx >= 0 && bx < blockImageSize && by >= 0 && by < blockImageSize)
                            {
                                unsigned char* fp = fullImage->data(px, py);
                                unsigned char* bp = blImage->data(bx, by);
                                memcpy(bp, fp, 4 * sizeof(unsigned char));
                            }
                        }
                    }

                    std::ostringstream filename;
                    filename << "(" << blX << "," << blY << ")." << mOptions->mOutputImageFormat;
                    std::string filenameStr = filename.str();
                    auto path = dir / Misc::StringUtils::stringToU8String(filenameStr);
                    if (!writeImage(blImage.get(), path))
                    {
                        Log(Debug::Error) << "Failed to save \"" << path.string() << "\"";
                    }
                    if (fileNames != nullptr)
                    {
                        fileNames->push_back(filenameStr);
                    }
                }
            }
        }
    }


    void MapExtractor::saveWorldMapTexture()
    {
        drawWorldMapTextureOutline();

        auto path = mOptions->mWorldMapOutput / (u8"map." + Misc::StringUtils::stringToU8String(mOptions->mOutputImageFormat));
        if (!writeImage(mGlobalMap->mImage, path))
        {
            Log(Debug::Error) << "Failed to save \"" << path.string() << "\"";
        }

        std::list<std::string> blockFiles = {};
        saveWorldMapTextureBlocks(mGlobalMap->mImage, mOptions->mWorldMapOutput, mOptions->mWorldMapPixelsPerCell, &blockFiles);

        saveWorldMapInfo(mOptions->mWorldMapOutput, &blockFiles, mOptions->mWorldMapPixelsPerCell);

        mGlobalMap->mImage = nullptr;
        mGlobalMap->mAlphaImage = nullptr;
    }


    void MapExtractor::saveWorldMapInfo(const std::filesystem::path& dir, std::list<std::string>* fileNames, int pixelsPerCell)
    {
        std::filesystem::path path = dir / u8"mapInfo.yaml";
        std::ofstream file(path);

        if (!file)
            return;

        const auto sClock = std::chrono::system_clock::now();
        const auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(sClock.time_since_epoch()).count();
        const int gridMinX = mGlobalMap->mMinX;
        const int gridMinY = mGlobalMap->mMinY;
        const int gridMaxX = mGlobalMap->mMaxX;
        const int gridMaxY = mGlobalMap->mMaxY;
        const int width = (gridMaxX - gridMinX + 1) * pixelsPerCell;
        const int height = (gridMaxY - gridMinY + 1) * pixelsPerCell;
        const auto bColor = mGlobalMap->mWaterColor;

        file << "version: 2\n";
        file << "time: " << timestamp << "\n";
        file << "width: " << width << "\n";
        file << "height: " << height << "\n";
        file << "pixelsPerCell: " << pixelsPerCell << "\n";
        file << "waterWithAlpha: true\n";
        file << "gridX:\n";
        file << "  min: " << gridMinX << "\n";
        file << "  max: " << gridMaxX << "\n";
        file << "gridY:\n";
        file << "  min: " << gridMinY << "\n";
        file << "  max: " << gridMaxY << "\n";
        file << "file: \"map." << mOptions->mOutputImageFormat << "\"\n";
        file << "ext: \"." << mOptions->mOutputImageFormat << "\"\n";
        file << "bColor: [" << bColor.x() << ", " << bColor.y() << ", " << bColor.z() << "]\n";

        if (fileNames != nullptr)
        {
            file << "textures:\n";

            for (auto f : *fileNames)
            {
                file << "  \"" << f << "\": 1\n";
            }
        }

        file.close();
    }


    void MapExtractor::buildAndSaveTilemapTexture()
    {
        if (mOptions->mTilemapDownscaleFactor <= 0)
            return;

        const int pixelsPerCell = mOptions->mLocalMapSize / mOptions->mTilemapDownscaleFactor;
        const int minX = mGlobalMap->mMinX;
        const int minY = mGlobalMap->mMinY;
        const int maxX = mGlobalMap->mMaxX;
        const int maxY = mGlobalMap->mMaxY;
        const int width = (maxX - minX + 1) * pixelsPerCell;
        const int height = (maxY - minY + 1) * pixelsPerCell;
        const auto waterColor = mGlobalMap->mWaterColor;
        unsigned char waterColorArr[4] = {
            static_cast<unsigned char>(waterColor.r() * 255),
            static_cast<unsigned char>(waterColor.g() * 255),
            static_cast<unsigned char>(waterColor.b() * 255),
            0
        };

        osg::ref_ptr<osg::Image> image = new osg::Image();
        image->allocateImage(width, height, 1, GL_RGBA, GL_UNSIGNED_BYTE);

        fillImageBlock(image, waterColorArr, 0, width, 0, height);

        for (int grx = minX; grx <= maxX; grx++)
        {
            for (int gry = minY; gry <= maxY; gry++)
            {
                std::ostringstream filename;
                filename << "p(" << grx << "," << gry << ").png";
                std::filesystem::path path = mOptions->mTempTileMapOutput / Misc::StringUtils::stringToU8String(filename.str());
                
                if (!std::filesystem::exists(path))
                    continue;

                osg::ref_ptr<osg::Image> pImage = osgDB::readImageFile(path.string());
                if (pImage == nullptr || pImage->s() != pixelsPerCell || pImage->t() != pixelsPerCell)
                    continue;

                for (int x = 0; x < pixelsPerCell; x++)
                {
                    for (int y = 0; y < pixelsPerCell; y++)
                    {
                        const auto dest = image->data((grx - minX) * pixelsPerCell + x, (gry - minY) * pixelsPerCell + y);
                        const auto sr = pImage->data(x, y);
                        memcpy(dest, sr, 4 * sizeof(unsigned char));
                    }
                }
            }
        }

        std::string filename = "map." + mOptions->mOutputImageFormat;
        auto path = mOptions->mTileMapOutput / Misc::StringUtils::stringToU8String(filename);
        if (!writeImage(image.get(), path))
        {
            Log(Debug::Error) << "Failed to save \"" << path.string() << "\"";
        }

        std::list<std::string> blockFiles = {};
        saveWorldMapTextureBlocks(image, mOptions->mTileMapOutput, pixelsPerCell, &blockFiles);

        saveWorldMapInfo(mOptions->mTileMapOutput, &blockFiles, pixelsPerCell);

        clearDirectory(mOptions->mTempTileMapOutput, mOptions->mOutputImageFormat);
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
        if (mTilemapRequested)
        {
            mTilemapRequested = false;
            buildAndSaveTilemapTexture();
            MWBase::Environment::get().getLuaManager()->tileMapExtracted();
            return;
        }

        if (!mEnabled || mDone)
        {
            MWBase::Environment::get().getLuaManager()->freeFrame();
            return;
        }

        if (mWorldRequested)
        {
            saveWorldMapTexture();
            mWorldRequested = false;
            mRequested = true;
            MWBase::Environment::get().getLuaManager()->worldMapExtracted();
            return;
        }

        if (mRequested)
        {
            mRequested = false;
            mIterations = 0;
            if (mCell && mLocalMap->requestMap(mCell))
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

        if (++mIterations > 5 || saveCellTexture(mCell))
        {
            mDone = true;
            MWBase::Environment::get().getLuaManager()->mapExtracted(*mCell);
        }
    }
}
