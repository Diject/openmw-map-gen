#include "localmap.hpp"

#include <cstdint>

#include <osg/ComputeBoundsVisitor>
#include <osg/Geometry>
#include <osg/Fog>
#include <osg/Image>
#include <osg/PolygonMode>
#include <osg/Program>
#include <osg/Shader>
#include <osg/Texture2D>

#include <osgDB/ReadFile>

#include <components/debug/debuglog.hpp>
#include <components/esm3/fogstate.hpp>
#include <components/esm3/loadcell.hpp>
#include <components/files/memorystream.hpp>
#include <components/misc/constants.hpp>
#include <components/myguiplatform/myguitexture.hpp>
#include <components/sceneutil/depth.hpp>
#include <components/sceneutil/fog.hpp>
#include <components/sceneutil/lightmanager.hpp>
#include <components/sceneutil/nodecallback.hpp>
#include <components/sceneutil/rtt.hpp>
#include <components/sceneutil/shadow.hpp>
#include <components/sceneutil/visitor.hpp>
#include <components/settings/values.hpp>
#include <components/stereo/multiview.hpp>

#include "../mwbase/world.hpp"
#include "../mwbase/environment.hpp"
#include "../mwbase/windowmanager.hpp"

#include "../mwworld/cellstore.hpp"

#include "util.hpp"
#include "vismask.hpp"

namespace
{
    float square(float val)
    {
        return val * val;
    }

    std::pair<int, int> divideIntoSegments(const osg::BoundingBox& bounds, int mapSize)
    {
        osg::Vec2f min(bounds.xMin(), bounds.yMin());
        osg::Vec2f max(bounds.xMax(), bounds.yMax());
        osg::Vec2f length = max - min;
        const int segsX = static_cast<int>(std::ceil(length.x() / mapSize));
        const int segsY = static_cast<int>(std::ceil(length.y() / mapSize));
        return { segsX, segsY };
    }
}

namespace MWRender
{
    class LocalMapAlphaRenderToTexture : public SceneUtil::RTTNode
    {
    public:
        LocalMapAlphaRenderToTexture(osg::ref_ptr<osg::Program> shaderProgram, int res, osg::Texture* colorTexture,
            osg::Texture* depthTexture, osg::Texture* waterTexture, osg::Texture* waterDepthTexture);

        void setDefaults(osg::Camera* camera) override;

        osg::ref_ptr<osg::Texture> mColorTexture;
        osg::ref_ptr<osg::Texture> mDepthTexture;
        osg::ref_ptr<osg::Texture> mWaterTexture;
        osg::ref_ptr<osg::Texture> mWaterDepthTexture;
        osg::ref_ptr<osg::Geometry> mFullscreenGeometry;
        bool mActive = true;
    };

    class LocalMapRenderToTexture : public SceneUtil::RTTNode
    {
    public:
        LocalMapRenderToTexture(osg::Node* sceneRoot, int res, int mapWorldSize, float x, float y,
            const osg::Vec3d& upVector, float zmin, float zmax, unsigned int cullMask);

        void setDefaults(osg::Camera* camera) override;

        osg::Node* mSceneRoot;
        osg::Matrix mProjectionMatrix;
        osg::Matrix mViewMatrix;
        osg::ref_ptr<osg::Node> mAlphaRTT;
        osg::ref_ptr<LocalMapRenderToTexture> mWaterRTT;
        unsigned int mCullMask;
        bool mActive;
    };

    class AlphaCameraLocalUpdateCallback
        : public SceneUtil::NodeCallback<AlphaCameraLocalUpdateCallback, LocalMapAlphaRenderToTexture*>
    {
    public:
        void operator()(LocalMapAlphaRenderToTexture* node, osg::NodeVisitor* nv);
    };

    class CameraLocalUpdateCallback
        : public SceneUtil::NodeCallback<CameraLocalUpdateCallback, LocalMapRenderToTexture*>
    {
    public:
        void operator()(LocalMapRenderToTexture* node, osg::NodeVisitor* nv);
    };

    LocalMap::LocalMap(osg::Group* root)
        : mRoot(root)
        , mMapResolution(256)
        , mMapWorldSize(Constants::CellSizeInUnits)
        , mCellDistance(Constants::CellGridRadius)
        , mAngle(0.f)
        , mInterior(false)
        , mScale(1)
    {
        SceneUtil::FindByNameVisitor find("Scene Root");
        mRoot->accept(find);
        mSceneRoot = find.mFoundNode;
        if (!mSceneRoot)
            throw std::runtime_error("no scene root found");

        mAlphaShaderProgram = new osg::Program;
        mAlphaShaderProgram->addShader(new osg::Shader(osg::Shader::VERTEX, R"(
            #version 120
            varying vec2 uv;
            void main()
            {
                gl_Position = gl_Vertex;
                uv = gl_MultiTexCoord0.st;
            }
        )"));
        mAlphaShaderProgram->addShader(new osg::Shader(osg::Shader::FRAGMENT, R"(
            #version 120
            uniform sampler2D colorMap;
            uniform sampler2D depthMap;
            uniform sampler2D waterMap;
            uniform sampler2D waterDepthMap;
            uniform int reversedZ;
            varying vec2 uv;
            void main()
            {
                vec3 color = texture2D(colorMap, uv).rgb;
                float depth = texture2D(depthMap, uv).r;
                vec4 water = texture2D(waterMap, uv);
                float waterDepth = texture2D(waterDepthMap, uv).r;
                bool hasObject = reversedZ != 0 ? depth > 0.000001 : depth < 0.999999;
                bool waterAbove = reversedZ != 0 ? waterDepth > depth + 0.000001 : waterDepth < depth - 0.000001;
                if (!waterAbove)
                    water.a = 0.0;
                vec3 col = mix(color, water.rgb, water.a);
                gl_FragColor = hasObject ? vec4(col, 1.0) : vec4(0.0, 0.0, 0.0, 0.0);
            }
        )"));
    }

    LocalMap::~LocalMap()
    {
        for (auto& rtt : mLocalMapRTTs)
        {
            if (rtt->mAlphaRTT)
                mRoot->removeChild(rtt->mAlphaRTT.get());
            if (rtt->mWaterRTT)
                mRoot->removeChild(rtt->mWaterRTT.get());
            mRoot->removeChild(rtt);
        }
    }

    const osg::Vec2f LocalMap::rotatePoint(const osg::Vec2f& point, const osg::Vec2f& center, const float angle) const
    {
        return osg::Vec2f(
            std::cos(angle) * (point.x() - center.x()) - std::sin(angle) * (point.y() - center.y()) + center.x(),
            std::sin(angle) * (point.x() - center.x()) + std::cos(angle) * (point.y() - center.y()) + center.y());
    }

    void LocalMap::clear()
    {
        mExteriorSegments.clear();
        mInteriorSegments.clear();
    }

    void LocalMap::saveFogOfWar(MWWorld::CellStore* cell) const
    {
        if (!mInterior)
        {
            const auto it
                = mExteriorSegments.find(std::make_pair(cell->getCell()->getGridX(), cell->getCell()->getGridY()));
            if (it == mExteriorSegments.end())
                return;
            const MapSegment& segment = it->second;

            if (segment.mFogOfWarImage && segment.mHasFogState)
            {
                auto fog = std::make_unique<ESM::FogState>();
                fog->mFogTextures.emplace_back();

                segment.saveFogOfWar(fog->mFogTextures.back());

                cell->setFog(std::move(fog));
            }
        }
        else
        {
            auto segments = divideIntoSegments(mBounds, mMapWorldSize);

            auto fog = std::make_unique<ESM::FogState>();

            fog->mBounds.mMinX = mBounds.xMin();
            fog->mBounds.mMaxX = mBounds.xMax();
            fog->mBounds.mMinY = mBounds.yMin();
            fog->mBounds.mMaxY = mBounds.yMax();
            fog->mNorthMarkerAngle = mAngle;
            fog->mCenterX = mCenter.x();
            fog->mCenterY = mCenter.y();

            fog->mFogTextures.reserve(segments.first * segments.second);

            for (int x = 0; x < segments.first; ++x)
            {
                for (int y = 0; y < segments.second; ++y)
                {
                    const auto it = mInteriorSegments.find(std::make_pair(x, y));
                    if (it == mInteriorSegments.end())
                        continue;
                    const MapSegment& segment = it->second;
                    if (!segment.mHasFogState)
                        continue;
                    ESM::FogTexture& texture = fog->mFogTextures.emplace_back();
                    segment.saveFogOfWar(texture);
                    texture.mX = x;
                    texture.mY = y;
                }
            }

            cell->setFog(std::move(fog));
        }
    }

    void LocalMap::setupRenderToTexture(
        int segmentX, int segmentY, float left, float top, const osg::Vec3d& upVector, float zmin, float zmax, bool useRGBA = false)
    {
        int mapWorldSize = static_cast<int>(static_cast<float>(mMapWorldSize) / mScale);

        unsigned int cullMask = Mask_Scene | Mask_Terrain | Mask_Object | Mask_Static;
        if (!useRGBA)
            cullMask |= Mask_SimpleWater;

        auto rttNode = new LocalMapRenderToTexture(mSceneRoot, mMapResolution, mapWorldSize, left, top, upVector, zmin, zmax, cullMask);
        mLocalMapRTTs.emplace_back(rttNode);

        mRoot->addChild(mLocalMapRTTs.back());

        MapSegment& segment = mInterior ? mInteriorSegments[std::make_pair(segmentX, segmentY)]
                                        : mExteriorSegments[std::make_pair(segmentX, segmentY)];
        if (useRGBA)
            rttNode->setColorBufferInternalFormat(GL_RGBA);

        osg::Texture2D* colorTexture = static_cast<osg::Texture2D*>(mLocalMapRTTs.back()->getColorTexture(nullptr));

        if (useRGBA)
        {
            osg::Camera* captureCamera = static_cast<osg::Camera*>(mLocalMapRTTs.back()->getCamera(nullptr));
            osg::StateSet* captureStateSet = captureCamera->getOrCreateStateSet();
            captureStateSet->setDefine("FORCE_OPAQUE", "1", osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);
            osg::ref_ptr<SceneUtil::AutoDepth> depth = new SceneUtil::AutoDepth;
            depth->setWriteMask(true);
            captureStateSet->setAttributeAndModes(depth, osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);

            rttNode->mWaterRTT = new LocalMapRenderToTexture(mSceneRoot, mMapResolution, mapWorldSize, left, top,
                upVector, zmin, zmax, Mask_Scene | Mask_SimpleWater);
            rttNode->mWaterRTT->setColorBufferInternalFormat(GL_RGBA);
            mRoot->addChild(rttNode->mWaterRTT);

            osg::Texture* depthTexture = rttNode->getDepthTexture(nullptr);
            depthTexture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::NEAREST);
            depthTexture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::NEAREST);
            osg::Texture* waterTexture = rttNode->mWaterRTT->getColorTexture(nullptr);
            osg::Texture* waterDepthTexture = rttNode->mWaterRTT->getDepthTexture(nullptr);
            waterDepthTexture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::NEAREST);
            waterDepthTexture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::NEAREST);

            osg::Camera* waterCamera = rttNode->mWaterRTT->getCamera(nullptr);
            osg::StateSet* waterStateSet = waterCamera->getOrCreateStateSet();
            waterStateSet->setMode(GL_BLEND, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE);
            osg::ref_ptr<SceneUtil::AutoDepth> waterDepth = new SceneUtil::AutoDepth;
            waterDepth->setWriteMask(true);
            waterStateSet->setAttributeAndModes(waterDepth, osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);

            auto* alphaRTT = new LocalMapAlphaRenderToTexture(
                mAlphaShaderProgram, mMapResolution, colorTexture, depthTexture, waterTexture, waterDepthTexture);
            rttNode->mAlphaRTT = alphaRTT;
            mRoot->addChild(alphaRTT);

            segment.mMapTexture = static_cast<osg::Texture2D*>(alphaRTT->getColorTexture(nullptr));
            segment.mCamera = static_cast<osg::Camera*>(alphaRTT->getCamera(nullptr));
        }
        else
        {
            segment.mMapTexture = colorTexture;
            segment.mCamera = static_cast<osg::Camera*>(mLocalMapRTTs.back()->getCamera(nullptr));
        }

        segment.mMapImage = new osg::Image;
        segment.mMapImage->setPixelFormat(useRGBA ? GL_RGBA : GL_RGB);
        segment.mMapImage->setDataType(GL_UNSIGNED_BYTE);
        segment.mCamera->attach(osg::Camera::COLOR_BUFFER, segment.mMapImage);
    }

    bool LocalMap::requestMap(const MWWorld::CellStore* cell)
    {
        if (!cell->isExterior())
        {
            return requestInteriorMap(cell);
        }

        int cellX = cell->getCell()->getGridX();
        int cellY = cell->getCell()->getGridY();

        MapSegment& segment = mExteriorSegments[std::make_pair(cellX, cellY)];
        const std::uint8_t neighbourFlags = getExteriorNeighbourFlags(cellX, cellY);
        if (segment.mLastRenderNeighbourFlags != 0
            && (segment.mLastRenderNeighbourFlags & neighbourFlags) == neighbourFlags)
            return false;
        requestExteriorMap(cell, segment);
        segment.mLastRenderNeighbourFlags = neighbourFlags;
        return true;
    }

    void LocalMap::addCell(MWWorld::CellStore* cell)
    {
        if (cell->isExterior())
            mExteriorSegments.emplace(
                std::make_pair(cell->getCell()->getGridX(), cell->getCell()->getGridY()), MapSegment{});
    }

    void LocalMap::removeExteriorCell(int x, int y)
    {
        mExteriorSegments.erase({ x, y });
    }

    void LocalMap::removeCell(MWWorld::CellStore* cell)
    {
        saveFogOfWar(cell);

        if (!cell->isExterior())
            mInteriorSegments.clear();
    }

    osg::ref_ptr<osg::Texture2D> LocalMap::getMapTexture(int x, int y)
    {
        return osg::ref_ptr<osg::Texture2D>();
        // auto& segments(mInterior ? mInteriorSegments : mExteriorSegments);
        // SegmentMap::iterator found = segments.find(std::make_pair(x, y));
        // if (found == segments.end())
        //     return osg::ref_ptr<osg::Texture2D>();
        // else
        //     return found->second.mMapTexture;
    }

    osg::ref_ptr<osg::Image> LocalMap::getMapImage(int x, int y)
    {
        auto& segments(mInterior ? mInteriorSegments : mExteriorSegments);
        SegmentMap::iterator found = segments.find(std::make_pair(x, y));
        if (found != segments.end())
        {
            auto image = found->second.mMapImage;
            if (image != nullptr && image->data() != nullptr && image->t() > 0 && image->s() > 0)
                return found->second.mMapImage;
        }

        return nullptr;
    }

    std::unique_ptr<MyGUI::ITexture> LocalMap::makeMapGuiTexture(int x, int y)
    {
        osg::ref_ptr<osg::Texture2D> texture = getMapTexture(x, y);
        if (!texture)
            return nullptr;
        return std::make_unique<MyGUIPlatform::OSGTexture>(texture);
    }

    std::unique_ptr<MyGUI::ITexture> LocalMap::makeFogOfWarGuiTexture(int x, int y)
    {
        auto& segments(mInterior ? mInteriorSegments : mExteriorSegments);
        SegmentMap::iterator found = segments.find(std::make_pair(x, y));
        if (found == segments.end() || !found->second.mFogOfWarTexture)
            return nullptr;
        return std::make_unique<MyGUIPlatform::OSGTexture>(found->second.mFogOfWarTexture);
    }

    void LocalMap::cleanupCameras()
    {
        auto it = mLocalMapRTTs.begin();
        while (it != mLocalMapRTTs.end())
        {
            if (!(*it)->mActive)
            {
                if ((*it)->mAlphaRTT)
                    mRoot->removeChild((*it)->mAlphaRTT.get());
                if ((*it)->mWaterRTT)
                    mRoot->removeChild((*it)->mWaterRTT.get());
                mRoot->removeChild(*it);
                it = mLocalMapRTTs.erase(it);
            }
            else
                it++;
        }
    }

    void LocalMap::requestExteriorMap(const MWWorld::CellStore* cell, MapSegment& segment)
    {
        mInterior = false;
        mScale = 1.f;

        const int x = cell->getCell()->getGridX();
        const int y = cell->getCell()->getGridY();

        osg::BoundingSphere bound = mSceneRoot->getBound();
        float zmin = bound.center().z() - bound.radius();
        float zmax = bound.center().z() + bound.radius();

        setupRenderToTexture(x, y, x * mMapWorldSize + mMapWorldSize / 2.f, y * mMapWorldSize + mMapWorldSize / 2.f,
            osg::Vec3d(0, 1, 0), zmin, zmax);

        if (segment.mFogOfWarImage != nullptr)
            return;

        if (cell->getFog() && !cell->getFog()->mFogTextures.empty())
            segment.loadFogOfWar(cell->getFog()->mFogTextures.back());
        else
            segment.initFogOfWar();
    }

    static osg::Vec2f getNorthVector(const MWWorld::CellStore* cell)
    {
        MWWorld::ConstPtr northmarker = cell->searchConst(ESM::RefId::stringRefId("northmarker"));

        if (northmarker.isEmpty())
            return osg::Vec2f(0, 1);

        osg::Quat orient(-northmarker.getRefData().getPosition().rot[2], osg::Vec3f(0, 0, 1));
        osg::Vec3f dir = orient * osg::Vec3f(0, 1, 0);
        osg::Vec2f d(dir.x(), dir.y());
        return d;
    }

    float LocalMap::getCellImageScale() const
    {
        return mScale;
    }

    osg::BoundingBox& LocalMap::getBoundingBox()
    {
        return mBounds;
    }

    float LocalMap::getNorthAngle() const
    {
        return mAngle;
    }

    osg::Vec2f& LocalMap::getCenter()
    {
        return mCenter;
    }

    bool LocalMap::requestInteriorMap(const MWWorld::CellStore* cell)
    {
        osg::ComputeBoundsVisitor computeBoundsVisitor;
        computeBoundsVisitor.setTraversalMask(Mask_Scene | Mask_Terrain | Mask_Object | Mask_Static);
        mSceneRoot->accept(computeBoundsVisitor);

        osg::BoundingBox bounds = computeBoundsVisitor.getBoundingBox();

        const float obbSizeX = std::abs(bounds._max.x() - bounds._min.x());
        const float obbSizeY = std::abs(bounds._max.y() - bounds._min.y());
        std::set<std::pair<int, int>> occupied;
        bool hasBigBlock = false;

        if (obbSizeX > 16384 || obbSizeY > 16384)
        {
            hasBigBlock = true;

            const auto rayCasting = MWBase::Environment::get().getWorld()->getRayCasting();
            std::map<int, bool> occupiedY = {};
            const float step = 256.f;
            const float topLimit = bounds._max.z() + 32.f;
            const float bottomLimit = bounds._min.z() - 32.f;
            constexpr int mask = MWPhysics::CollisionType_World | MWPhysics::CollisionType_Door;
    
            float minX = FLT_MAX, maxX = FLT_MIN , minY = FLT_MAX, maxY = FLT_MIN;
            bool hasHit = false;

            const int sy = static_cast<int>(bounds._min.y() / step);
            const int ey = static_cast<int>(bounds._max.y() / step);
            for (float rx = bounds._min.x(); rx < bounds._max.x(); rx += step)
            {
                bool hasXHit = false;
                for (int ys = sy; ys < ey; ys++)
                {
                    float ry = static_cast<float>(ys) * step;

                    const MWPhysics::RayCastingResult rayRes = rayCasting->castRay(
                        osg::Vec3f(rx, ry, topLimit), osg::Vec3f(rx, ry, bottomLimit), mask);

                    if (rayRes.mHit)
                    {
                        hasXHit = true;

                        if (occupiedY.contains(ys))
                            continue;
                        occupiedY[ys] = true;
                        occupied.emplace(static_cast<int>(rx / static_cast<float>(mMapWorldSize)),
                            static_cast<int>(ry / static_cast<float>(mMapWorldSize)));

                        minY = std::min(minY, ry);
                        maxY = std::max(maxY, ry);
                    }
                }

                if (hasXHit)
                {
                    hasHit = true;
                    minX = std::min(minX, rx);
                    maxX = std::max(maxX, rx);
                }
            }

            if (!hasHit)
                return false;
            
            bounds.set(
                std::max(bounds._min.x(), minX - step), std::max(bounds._min.y(), minY - step), bounds.zMin(),
                std::min(bounds._max.x(), maxX + step), std::min(bounds._max.y(), maxY + step), bounds.zMax());
        }

        // If we're in an empty cell, bail out
        // The operations in this function are only valid for finite bounds
        if (!bounds.valid() || bounds.radius2() == 0.0)
            return false;

        mInterior = true;
        mExteriorSegments.clear();

        mBounds = bounds;

        // Get the cell's NorthMarker rotation. This is used to rotate the entire map.
        osg::Vec2f north = getNorthVector(cell);

        mAngle = std::atan2(north.x(), north.y());

        // Rotate the cell and merge the rotated corners to the bounding box
        osg::Vec2f origCenter(bounds.center().x(), bounds.center().y());
        osg::Vec3f origCorners[8];
        for (int i = 0; i < 8; ++i)
            origCorners[i] = mBounds.corner(i);

        for (int i = 0; i < 8; ++i)
        {
            osg::Vec3f corner = origCorners[i];
            osg::Vec2f corner2d(corner.x(), corner.y());
            corner2d = rotatePoint(corner2d, origCenter, mAngle);
            mBounds.expandBy(osg::Vec3f(corner2d.x(), corner2d.y(), 0));
        }

        // Do NOT change padding! This will break older savegames.
        // If the padding really needs to be changed, then it must be saved in the ESM::FogState and
        // assume the old (500) value as default for older savegames.
        const float padding = Constants::InteriorMapPadding;

        // Apply a little padding
        mBounds.set(mBounds._min - osg::Vec3f(padding, padding, 0.f), mBounds._max + osg::Vec3f(padding, padding, 0.f));

        float bbSizeX = std::abs(mBounds._max.x() - mBounds._min.x());
        float bbSizeY = std::abs(mBounds._max.y() - mBounds._min.y());
        float bbFullX = std::ceil(bbSizeX / mMapWorldSize) * mMapWorldSize;
        float bbFullY = std::ceil(bbSizeY / mMapWorldSize) * mMapWorldSize;
        mScale = std::min(bbFullX / bbSizeX, bbFullY / bbSizeY);

        float zMin = mBounds.zMin();
        float zMax = mBounds.zMax();
        mCenter = osg::Vec2f(mBounds.center().x(), mBounds.center().y());

        osg::Vec2f min(mBounds.xMin(), mBounds.yMin());

        osg::Quat cameraOrient(mAngle, osg::Vec3d(0, 0, -1));

        int mapWorldSize = static_cast<int>(static_cast<float>(mMapWorldSize) / mScale);

        auto segments = divideIntoSegments(mBounds, mapWorldSize);
        for (int x = 0; x < segments.first; ++x)
        {
            for (int y = 0; y < segments.second; ++y)
            {
                osg::Vec2f start
                    = min + osg::Vec2f(static_cast<float>(mapWorldSize * x), static_cast<float>(mapWorldSize * y));
                osg::Vec2f newcenter = start + osg::Vec2f(mapWorldSize / 2.f, mapWorldSize / 2.f);

                osg::Vec2f a = newcenter - mCenter;
                osg::Vec3f rotatedCenter = cameraOrient * (osg::Vec3f(a.x(), a.y(), 0));

                osg::Vec2f pos = osg::Vec2f(rotatedCenter.x(), rotatedCenter.y()) + mCenter;

                if (hasBigBlock)
                {
                    auto hasHit = [&]() -> bool {
                        const int sx = static_cast<int>(std::floor(pos.x() / static_cast<float>(mMapWorldSize))) - 1;
                        const int sy = static_cast<int>(std::floor(pos.y() / static_cast<float>(mMapWorldSize))) - 1;
                        for (int i = sx; i <= sx + 2; i++)
                        {
                            for (int j = sy; j <= sy + 2; j++)
                            {
                                if (occupied.contains({i, j}))
                                    return true;
                            }
                        }
                        return false;
                    };
                    
                    if (!hasHit())
                        continue;
                }

                setupRenderToTexture(x, y, pos.x(), pos.y(), osg::Vec3f(north.x(), north.y(), 0.f), zMin, zMax, true);
            }
        }

        return true;
    }

    void LocalMap::worldToInteriorMapPosition(osg::Vec2f pos, float& nX, float& nY, int& x, int& y) const
    {
        pos = rotatePoint(pos, mCenter, mAngle);

        osg::Vec2f min(mBounds.xMin(), mBounds.yMin());

        x = static_cast<int>(std::ceil((pos.x() - min.x()) / mMapWorldSize) - 1);
        y = static_cast<int>(std::ceil((pos.y() - min.y()) / mMapWorldSize) - 1);

        nX = (pos.x() - min.x() - mMapWorldSize * x) / mMapWorldSize;
        nY = 1.0f - (pos.y() - min.y() - mMapWorldSize * y) / mMapWorldSize;
    }

    osg::Vec2f LocalMap::interiorMapToWorldPosition(float nX, float nY, int x, int y) const
    {
        osg::Vec2f min(mBounds.xMin(), mBounds.yMin());
        osg::Vec2f pos(mMapWorldSize * (nX + x) + min.x(), mMapWorldSize * (1.0f - nY + y) + min.y());

        pos = rotatePoint(pos, mCenter, -mAngle);
        return pos;
    }

    bool LocalMap::isPositionExplored(float nX, float nY, int x, int y)
    {
        auto& segments(mInterior ? mInteriorSegments : mExteriorSegments);
        const MapSegment& segment = segments[std::make_pair(x, y)];
        if (!segment.mFogOfWarImage)
            return false;

        nX = std::clamp(nX, 0.f, 1.f);
        nY = std::clamp(nY, 0.f, 1.f);

        int texU = static_cast<int>((sFogOfWarResolution - 1) * nX);
        int texV = static_cast<int>((sFogOfWarResolution - 1) * nY);

        const std::uint32_t clr
            = reinterpret_cast<const uint32_t*>(segment.mFogOfWarImage->data())[texV * sFogOfWarResolution + texU];
        uint8_t alpha = (clr >> 24);
        return alpha < 200;
    }

    osg::Group* LocalMap::getRoot()
    {
        return mRoot;
    }

    void LocalMap::updatePlayer(const osg::Vec3f& position, const osg::Quat& orientation, float& u, float& v, int& x,
        int& y, osg::Vec3f& direction)
    {
        // retrieve the x,y grid coordinates the player is in
        osg::Vec2f pos(position.x(), position.y());

        if (mInterior)
        {
            worldToInteriorMapPosition(pos, u, v, x, y);

            osg::Quat cameraOrient(mAngle, osg::Vec3(0, 0, -1));
            direction = orientation * cameraOrient.inverse() * osg::Vec3f(0, 1, 0);
        }
        else
        {
            direction = orientation * osg::Vec3f(0, 1, 0);

            x = static_cast<int>(std::ceil(pos.x() / mMapWorldSize) - 1);
            y = static_cast<int>(std::ceil(pos.y() / mMapWorldSize) - 1);

            // convert from world coordinates to texture UV coordinates
            u = std::abs((pos.x() - (mMapWorldSize * x)) / mMapWorldSize);
            v = 1.0f - std::abs((pos.y() - (mMapWorldSize * y)) / mMapWorldSize);
        }

        // explore radius (squared)
        const float exploreRadius = 0.17f * (sFogOfWarResolution - 1); // explore radius from 0 to sFogOfWarResolution-1
        const float sqrExploreRadius = square(exploreRadius);
        const float exploreRadiusUV = exploreRadius / sFogOfWarResolution; // explore radius from 0 to 1 (UV space)

        // change the affected fog of war textures (in a 3x3 grid around the player)
        for (int mx = -mCellDistance; mx <= mCellDistance; ++mx)
        {
            for (int my = -mCellDistance; my <= mCellDistance; ++my)
            {
                // is this texture affected at all?
                bool affected = false;
                if (mx == 0 && my == 0) // the player is always in the center of the 3x3 grid
                    affected = true;
                else
                {
                    bool affectsX = (mx > 0) ? (u + exploreRadiusUV > 1) : (u - exploreRadiusUV < 0);
                    bool affectsY = (my > 0) ? (v + exploreRadiusUV > 1) : (v - exploreRadiusUV < 0);
                    affected = (affectsX && (my == 0)) || (affectsY && mx == 0) || (affectsX && affectsY);
                }

                if (!affected)
                    continue;

                int texX = x + mx;
                int texY = y + my * -1;

                auto& segments(mInterior ? mInteriorSegments : mExteriorSegments);
                MapSegment& segment = segments[std::make_pair(texX, texY)];

                if (!segment.mFogOfWarImage || !segment.mMapTexture)
                    continue;

                std::uint32_t* data = reinterpret_cast<std::uint32_t*>(segment.mFogOfWarImage->data());
                bool changed = false;
                for (int texV = 0; texV < sFogOfWarResolution; ++texV)
                {
                    for (int texU = 0; texU < sFogOfWarResolution; ++texU)
                    {
                        float sqrDist = square((texU + mx * (sFogOfWarResolution - 1)) - u * (sFogOfWarResolution - 1))
                            + square((texV + my * (sFogOfWarResolution - 1)) - v * (sFogOfWarResolution - 1));

                        const std::uint8_t alpha = std::min<std::uint8_t>(*data >> 24,
                            static_cast<std::uint8_t>(std::clamp(sqrDist / sqrExploreRadius, 0.f, 1.f) * 255));
                        std::uint32_t val = static_cast<std::uint32_t>(alpha << 24);
                        if (*data != val)
                        {
                            *data = val;
                            changed = true;
                        }

                        ++data;
                    }
                }

                if (changed)
                {
                    segment.mHasFogState = true;
                    segment.mFogOfWarImage->dirty();
                }
            }
        }
    }

    std::uint8_t LocalMap::getExteriorNeighbourFlags(int cellX, int cellY) const
    {
        constexpr std::tuple<NeighbourCellFlag, int, int> flags[] = {
            { NeighbourCellTopLeft, -1, -1 },
            { NeighbourCellTopCenter, 0, -1 },
            { NeighbourCellTopRight, 1, -1 },
            { NeighbourCellMiddleLeft, -1, 0 },
            { NeighbourCellMiddleRight, 1, 0 },
            { NeighbourCellBottomLeft, -1, 1 },
            { NeighbourCellBottomCenter, 0, 1 },
            { NeighbourCellBottomRight, 1, 1 },
        };
        std::uint8_t result = 0;
        for (const auto& [flag, dx, dy] : flags)
        {
            auto it = mExteriorSegments.find(std::pair(cellX + dx, cellY + dy));
            if (it != mExteriorSegments.end() && it->second.mMapTexture)
                result |= flag;
        }
        return result;
    }

    MyGUI::IntRect LocalMap::getInteriorGrid() const
    {
        auto segments = divideIntoSegments(mBounds, mMapWorldSize);
        return { -1, -1, segments.first, segments.second };
    }

    void LocalMap::MapSegment::createFogOfWarTexture()
    {
        if (mFogOfWarTexture)
            return;
        mFogOfWarTexture = new osg::Texture2D;
        // TODO: synchronize access? for now, the worst that could happen is the draw thread jumping a frame ahead.
        // mFogOfWarTexture->setDataVariance(osg::Object::DYNAMIC);
        mFogOfWarTexture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::LINEAR);
        mFogOfWarTexture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::LINEAR);
        mFogOfWarTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
        mFogOfWarTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
        mFogOfWarTexture->setUnRefImageDataAfterApply(false);
        mFogOfWarTexture->setImage(mFogOfWarImage);
    }

    void LocalMap::MapSegment::initFogOfWar()
    {
        mFogOfWarImage = new osg::Image;
        // Assign a PixelBufferObject for asynchronous transfer of data to the GPU
        mFogOfWarImage->setPixelBufferObject(new osg::PixelBufferObject);
        mFogOfWarImage->allocateImage(sFogOfWarResolution, sFogOfWarResolution, 1, GL_RGBA, GL_UNSIGNED_BYTE);
        assert(mFogOfWarImage->isDataContiguous());
        std::vector<uint32_t> data;
        data.resize(sFogOfWarResolution * sFogOfWarResolution, 0xff000000);

        memcpy(mFogOfWarImage->data(), data.data(), data.size() * 4);

        createFogOfWarTexture();
    }

    void LocalMap::MapSegment::loadFogOfWar(const ESM::FogTexture& esm)
    {
        const std::vector<char>& data = esm.mImageData;
        if (data.empty())
        {
            initFogOfWar();
            return;
        }

        // Saves at or below ESM::MaxOldFogOfWarFormatVersion hold TGA here, newer ones PNG.
        // Decoding the legacy format directly is why components/esm3 no longer has to
        // transcode it to PNG on load, which cost a decode and a re-encode per tile.
        const std::string extension = esm.mLegacyTgaImageData ? "tga" : "png";

        osgDB::ReaderWriter* readerwriter = osgDB::Registry::instance()->getReaderWriterForExtension(extension);
        if (!readerwriter)
        {
            Log(Debug::Error) << "Error: Unable to load fog, can't find a " << extension << " ReaderWriter";
            return;
        }

        Files::IMemStream in(data.data(), data.size());

        osgDB::ReaderWriter::ReadResult result = readerwriter->readImage(in);
        if (!result.success())
        {
            Log(Debug::Error) << "Error: Failed to read fog: " << result.message() << " code " << result.status();
            return;
        }

        mFogOfWarImage = result.getImage();
        mFogOfWarImage->flipVertical();
        mFogOfWarImage->dirty();

        createFogOfWarTexture();
        mHasFogState = true;
    }

    void LocalMap::MapSegment::saveFogOfWar(ESM::FogTexture& fog) const
    {
        if (!mFogOfWarImage)
            return;

        std::ostringstream ostream;

        osgDB::ReaderWriter* readerwriter = osgDB::Registry::instance()->getReaderWriterForExtension("png");
        if (!readerwriter)
        {
            Log(Debug::Error) << "Error: Unable to write fog, can't find a png ReaderWriter";
            return;
        }

        // extra flips are unfortunate, but required for compatibility with older versions
        mFogOfWarImage->flipVertical();
        osgDB::ReaderWriter::WriteResult result = readerwriter->writeImage(*mFogOfWarImage, ostream);
        if (!result.success())
        {
            Log(Debug::Error) << "Error: Unable to write fog: " << result.message() << " code " << result.status();
            return;
        }
        mFogOfWarImage->flipVertical();

        std::string data = ostream.str();
        fog.mImageData = std::vector<char>(data.begin(), data.end());
    }

    LocalMapRenderToTexture::LocalMapRenderToTexture(osg::Node* sceneRoot, int res, int mapWorldSize, float x, float y,
        const osg::Vec3d& upVector, float zmin, float zmax, unsigned int cullMask)
        : RTTNode(res, res, 0, false, 0, StereoAwareness::Unaware_MultiViewShaders, shouldAddMSAAIntermediateTarget())
        , mSceneRoot(sceneRoot)
        , mCullMask(cullMask)
        , mActive(true)
    {
        setNodeMask(Mask_RenderToTexture);

        if (SceneUtil::AutoDepth::isReversed())
            mProjectionMatrix = SceneUtil::getReversedZProjectionMatrixAsOrtho(
                -mapWorldSize / 2, mapWorldSize / 2, -mapWorldSize / 2, mapWorldSize / 2, 5, (zmax - zmin) + 10);
        else
            mProjectionMatrix.makeOrtho(
                -mapWorldSize / 2, mapWorldSize / 2, -mapWorldSize / 2, mapWorldSize / 2, 5, (zmax - zmin) + 10);

        mViewMatrix.makeLookAt(osg::Vec3d(x, y, zmax + 5), osg::Vec3d(x, y, zmin), upVector);

        setUpdateCallback(new CameraLocalUpdateCallback);
        setDepthBufferInternalFormat(GL_DEPTH24_STENCIL8);
    }

    LocalMapAlphaRenderToTexture::LocalMapAlphaRenderToTexture(osg::ref_ptr<osg::Program> shaderProgram, int res,
            osg::Texture* colorTexture, osg::Texture* depthTexture, osg::Texture* waterTexture,
            osg::Texture* waterDepthTexture)
        : RTTNode(res, res, 0, false, 1, StereoAwareness::Unaware_MultiViewShaders, false)
        , mColorTexture(colorTexture)
        , mDepthTexture(depthTexture)
        , mWaterTexture(waterTexture)
        , mWaterDepthTexture(waterDepthTexture)
        , mFullscreenGeometry(new osg::Geometry)
    {
        setNodeMask(Mask_RenderToTexture);
        setColorBufferInternalFormat(GL_RGBA);
        mFullscreenGeometry->setUseDisplayList(false);
        mFullscreenGeometry->setUseVertexBufferObjects(true);

        osg::ref_ptr<osg::Vec3Array> vertices = new osg::Vec3Array;
        vertices->push_back(osg::Vec3(-1.f, -1.f, 0.f));
        vertices->push_back(osg::Vec3(3.f, -1.f, 0.f));
        vertices->push_back(osg::Vec3(-1.f, 3.f, 0.f));
        mFullscreenGeometry->setVertexArray(vertices);

        osg::ref_ptr<osg::Vec2Array> texCoords = new osg::Vec2Array;
        texCoords->push_back(osg::Vec2(0.f, 0.f));
        texCoords->push_back(osg::Vec2(2.f, 0.f));
        texCoords->push_back(osg::Vec2(0.f, 2.f));
        mFullscreenGeometry->setTexCoordArray(0, texCoords);
        mFullscreenGeometry->addPrimitiveSet(new osg::DrawArrays(osg::PrimitiveSet::TRIANGLES, 0, 3));

        osg::StateSet* stateset = mFullscreenGeometry->getOrCreateStateSet();
        stateset->setAttributeAndModes(shaderProgram, osg::StateAttribute::ON);
        stateset->setTextureAttributeAndModes(0, mColorTexture, osg::StateAttribute::ON);
        stateset->setTextureAttributeAndModes(1, mDepthTexture, osg::StateAttribute::ON);
        stateset->setTextureAttributeAndModes(2, mWaterTexture, osg::StateAttribute::ON);
        stateset->setTextureAttributeAndModes(3, mWaterDepthTexture, osg::StateAttribute::ON);
        stateset->addUniform(new osg::Uniform("colorMap", 0));
        stateset->addUniform(new osg::Uniform("depthMap", 1));
        stateset->addUniform(new osg::Uniform("waterMap", 2));
        stateset->addUniform(new osg::Uniform("waterDepthMap", 3));
        stateset->addUniform(new osg::Uniform("reversedZ", SceneUtil::AutoDepth::isReversed() ? 1 : 0));
        stateset->setMode(GL_BLEND, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE);
        stateset->setMode(GL_DEPTH_TEST, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE);
        stateset->setMode(GL_CULL_FACE, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE);

        setUpdateCallback(new AlphaCameraLocalUpdateCallback);
    }

    void LocalMapAlphaRenderToTexture::setDefaults(osg::Camera* camera)
    {
        camera->setReferenceFrame(osg::Camera::ABSOLUTE_RF);
        camera->setRenderTargetImplementation(osg::Camera::FRAME_BUFFER_OBJECT);
        camera->setClearColor(osg::Vec4(0.f, 0.f, 0.f, 0.f));
        camera->setClearMask(GL_COLOR_BUFFER_BIT);
        camera->setComputeNearFarMode(osg::Camera::DO_NOT_COMPUTE_NEAR_FAR);
        camera->setProjectionMatrix(osg::Matrix::identity());
        camera->setViewMatrix(osg::Matrix::identity());
        camera->setNodeMask(Mask_RenderToTexture);
        camera->addChild(mFullscreenGeometry);
    }

    void LocalMapRenderToTexture::setDefaults(osg::Camera* camera)
    {
        // Disable small feature culling, it's not going to be reliable for this camera
        osg::Camera::CullingMode cullingMode
            = (osg::Camera::DEFAULT_CULLING | osg::Camera::FAR_PLANE_CULLING) & ~(osg::Camera::SMALL_FEATURE_CULLING);
        camera->setCullingMode(cullingMode);

        SceneUtil::setCameraClearDepth(camera);
        camera->setComputeNearFarMode(osg::Camera::DO_NOT_COMPUTE_NEAR_FAR);
        camera->setReferenceFrame(osg::Camera::ABSOLUTE_RF_INHERIT_VIEWPOINT);
        camera->setRenderTargetImplementation(osg::Camera::FRAME_BUFFER_OBJECT, osg::Camera::PIXEL_BUFFER_RTT);
        camera->setClearColor(osg::Vec4(0.f, 0.f, 0.f, 0.f));
        camera->setClearMask(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        camera->setRenderOrder(osg::Camera::PRE_RENDER);

        camera->setCullMask(mCullMask);
        camera->setCullMaskLeft(mCullMask);
        camera->setCullMaskRight(mCullMask);
        camera->setNodeMask(Mask_RenderToTexture);
        camera->setProjectionMatrix(mProjectionMatrix);
        camera->setViewMatrix(mViewMatrix);

        auto* stateset = camera->getOrCreateStateSet();

        stateset->setAttribute(new osg::PolygonMode(osg::PolygonMode::FRONT_AND_BACK, osg::PolygonMode::FILL),
            osg::StateAttribute::OVERRIDE);
        stateset->addUniform(new osg::Uniform("projectionMatrix", static_cast<osg::Matrixf>(mProjectionMatrix)),
            osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);

        if (Stereo::getMultiview())
            Stereo::setMultiviewMatrices(stateset, { mProjectionMatrix, mProjectionMatrix });

        SceneUtil::disableFog(*stateset, osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE);

        // turn of sky blending
        stateset->addUniform(new osg::Uniform("far", 10000000.0f));
        stateset->addUniform(new osg::Uniform("skyBlendingStart", 8000000.0f));
        stateset->addUniform(new osg::Uniform("screenRes", osg::Vec2f{ 1, 1 }));

        SceneUtil::Light light;
        light.setPosition(osg::Vec4(-0.3f, -0.3f, 0.7f, 0.f));
        light.setDiffuse(osg::Vec4(0.7f, 0.7f, 0.7f, 1.f));
        light.setAmbient(osg::Vec4(0.3f, 0.3f, 0.3f, 1.f));
        light.setSpecular(osg::Vec4(0, 0, 0, 0));
        light.setConstantAttenuation(1.f);
        light.setLinearAttenuation(0.f);
        light.setQuadraticAttenuation(0.f);

        SceneUtil::ShadowManager::instance().disableShadowsForStateSet(*stateset);

        // override sun for local map
        SceneUtil::configureStateSetSunOverride(&light, stateset);

        camera->addChild(mSceneRoot);
    }

    void CameraLocalUpdateCallback::operator()(LocalMapRenderToTexture* node, osg::NodeVisitor* nv)
    {
        if (!node->mActive)
            node->setNodeMask(0);

        node->mActive = false;

        // Rtt-nodes do not forward update traversal to their cameras so we can traverse safely.
        // Traverse in case there are nested callbacks.
        traverse(node, nv);
    }

    void AlphaCameraLocalUpdateCallback::operator()(LocalMapAlphaRenderToTexture* node, osg::NodeVisitor* nv)
    {
        if (!node->mActive)
            node->setNodeMask(0);

        node->mActive = false;
        traverse(node, nv);
    }

}
