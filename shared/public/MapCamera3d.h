/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "Camera3dConfig.h"
#include "CameraInterface.h"
#include "CameraInterpolation.h"
#include "Coord.h"
#include "CoordAnimation.h"
#include "CoordinateSystemIdentifiers.h"
#include "CoordinateConversionHelperInterface.h"
#include "DoubleAnimation.h"
#include "LogarithmicDepthSettings.h"
#include "MapCamera3dInterface.h"
#include "MapCameraOrbitAccess.h"
#include "MapCamera3dMode.h"
#include "MapCameraInterface.h"
#include "MapCameraListenerInterface.h"
#include "MapCameraInertia.h"
#include "MapCoordinateSystem.h"
#include "SimpleTouchInterface.h"
#include "TerrainElevationAccess.h"
#include "TiltGestureTarget.h"
#include "Vec2F.h"
#include "Vec2I.h"
#include "Vec3D.h"
#include "Vec4D.h"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

class TrackedCoordinate;
class TrackedCoordinateCallbackInterface;
class TrackedCoordinateInterface;
class Tiled2dMapElevationProvider;
struct ElevationTileReference;

class MapCamera3d : public MapCameraInterface,
                    public MapCamera3dInterface,
                    public MapCameraOrbitAccess,
                    public TerrainElevationAccess,
                    public CameraInterface,
                    public SimpleTouchInterface,
                    public TiltGestureTarget,
                    public std::enable_shared_from_this<MapCamera3d> {
  public:
    MapCamera3d(const std::shared_ptr<MapInterface> &mapInterface, float screenDensityPpi);

    ~MapCamera3d(){};

    std::optional<MapCameraOrbitState> captureOrbitState() override;
    bool ownsOrbitState(const std::string &owner, const MapCameraOrbitState &expected) override;
    bool constrainOrbitState(MapCameraOrbitState &state) override;
    void adjustOrbitState(MapCameraOrbitState &state, double rotationDelta, double pitchDelta, double zoomScale) override;
    bool applyOrbitState(MapCameraOrbitState &state, const std::string &owner, const MapCameraOrbitState &expected,
                         bool userInteraction = false) override;
    void restoreZoomLimitsPreservingView(double minZoom, double maxZoom) override;

    void freeze(bool freeze) override;
    bool isTiltGestureEnabled() override;
    void applyTiltGesture(float deltaPoints) override;

    void setPitchLimits(std::optional<float> minPitchDegrees, std::optional<float> maxPitchDegrees) override;
    std::optional<float> getMinPitch() override;
    std::optional<float> getMaxPitch() override;
    float getPitch() override;
    void setPitch(float pitchDegrees) override;
    void setVerticalFieldOfView(std::optional<float> degrees) override;
    std::optional<float> getVerticalFieldOfView() override;

    virtual void moveToCenterPositionZoom(const ::Coord &centerPosition, double zoom, bool animated) override;

    virtual void moveToCenterPosition(const ::Coord &centerPosition, bool animated) override;

    virtual void moveToBoundingBox(const ::RectCoord &boundingBox, float paddingPc, bool animated, std::optional<double> minZoom,
                                   std::optional<double> maxZoom) override;

    virtual ::Coord getCenterPosition() override;

    virtual void setZoom(double zoom, bool animated) override;

    virtual double getZoom() override;

    virtual void setRotation(float angle, bool animated) override;

    virtual float getRotation() override;

    virtual void setMinZoom(double zoomMin) override;

    virtual void setMaxZoom(double zoomMax) override;

    virtual double getMinZoom() override;

    virtual double getMaxZoom() override;

    virtual void setBounds(const ::RectCoord &bounds) override;

    virtual ::RectCoord getBounds() override;

    virtual bool isInBounds(const ::Coord &coords) override;

    virtual void setPaddingLeft(float padding) override;

    virtual void setPaddingRight(float padding) override;

    virtual void setPaddingTop(float padding) override;

    virtual void setPaddingBottom(float padding) override;

    virtual void addListener(const std::shared_ptr<MapCameraListenerInterface> &listener) override;

    virtual void removeListener(const std::shared_ptr<MapCameraListenerInterface> &listener) override;

    virtual std::shared_ptr<::CameraInterface> asCameraInterface() override;

    virtual std::vector<float> getVpMatrix() override;

    struct RenderState {
        std::vector<float> viewMatrix;
        std::vector<float> projectionMatrix;
        std::vector<float> viewProjectionMatrix;
        Vec3D origin;
        Vec3D cameraPosition; // Relative to origin, in unit-sphere Cartesian coordinates.
        double scalingFactor = 0.0; // Map units per pixel, published with the matrices.
        Vec2I viewportSize{0, 0}; // Dimensions used to compute this frame's matrices.
    };

    std::optional<RenderState> getRenderState();

    void updateMatrices();

    std::optional<std::tuple<std::vector<double>, std::vector<double>, Vec3D>> computeMatrices(const Coord &focusCoord, bool onlyReturnResult,
                                                                                        bool storeClearanceZoom = false);

    virtual ::Vec3D getOrigin() override;

    virtual ::LogarithmicDepthSettings getLogarithmicDepthSettings() override;

    virtual std::optional<std::vector<double>> getLastVpMatrixD() override;

    std::optional<std::vector<float>> getLastVpMatrix() override;

    std::optional<std::vector<float>> getLastInverseVpMatrix() override;

    std::optional<::RectCoord> getLastVpMatrixViewBounds() override;

    std::optional<float> getLastVpMatrixRotation() override;

    std::optional<float> getLastVpMatrixZoom() override;

    std::optional<::Vec3D> getLastCameraPosition() override;

    /** this method is called just before the update methods on all layers */
    virtual void update() override;

    virtual std::vector<float> getInvariantModelMatrix(const ::Coord &coordinate, bool scaleInvariant,
                                                       bool rotationInvariant) override;

    virtual bool onTouchDown(const ::Vec2F &posScreen) override;

    virtual bool onMove(const ::Vec2F &deltaScreen, bool confirmed, bool doubleClick) override;

    virtual bool onMoveComplete() override;

    virtual bool onOneFingerDoubleClickMoveComplete() override;

    virtual bool onTwoFingerClick(const ::Vec2F &posScreen1, const ::Vec2F &posScreen2) override;

    virtual bool onDoubleClick(const ::Vec2F &posScreen) override;

    virtual bool onTwoFingerMove(const std::vector<::Vec2F> &posScreenOld, const std::vector<::Vec2F> &posScreenNew) override;

    virtual bool onTwoFingerMoveComplete() override;

    virtual bool onScroll(const ::Vec2F &posScreen, float scrollDelta) override;

    virtual void clearTouch() override;

    virtual void viewportSizeChanged() override;

    virtual RectCoord getVisibleRect() override;

    virtual RectCoord getPaddingAdjustedVisibleRect() override;

    virtual ::Coord coordFromScreenPosition(const ::Vec2F &posScreen) override;

    virtual ::Coord coordFromScreenPositionZoom(const ::Vec2F &posScreen, float zoom) override;

    Vec2F screenPosFromCoord(const Coord &coord) override;

    virtual ::Vec2F screenPosFromCoordZoom(const ::Coord &coord, float zoom) override;

    virtual std::shared_ptr<TrackedCoordinateInterface> createTrackedCoordinate(
        const ::Coord &coordinate,
        const std::shared_ptr<TrackedCoordinateCallbackInterface> &callback) override;

    bool coordIsVisibleOnScreen(const ::Coord &coord, float paddingPc) override;

    bool gluInvertMatrix(const std::vector<double> &m, std::vector<double> &invOut);

    virtual double mapUnitsFromPixels(double distancePx) override;

    virtual double getScalingFactor() override;

    virtual void setRotationEnabled(bool enabled) override;

    virtual void setSnapToNorthEnabled(bool enabled) override;

    void setBoundsRestrictWholeVisibleRect(bool centerOnly) override;

    virtual float getScreenDensityPpi() override;

    std::shared_ptr<MapCamera3dInterface> asMapCamera3d() override;

    void setCameraConfig(const Camera3dConfig &config, std::optional<float> durationSeconds, std::optional<float> targetZoom,
                         const std::optional<::Coord> &targetCoordinate) override;

    Camera3dConfig getCameraConfig() override;

    ::MapCamera3dMode getCameraMode() override;

    void setCameraMode(::MapCamera3dMode mode) override;

    bool isPoseCameraActive() override;

    void setPoseCamera(const ::Coord &position, float yawDegrees, float pitchDegrees, float rollDegrees,
                       float verticalFovDegrees) override;

    void setPoseCameraWithProjection(const ::Coord &position, float yawDegrees, float pitchDegrees, float rollDegrees,
                                     float verticalFovDegrees, const std::vector<float> &projectionMatrix) override;

    void clearPoseCamera() override;

    std::optional<::Coord> getPoseCameraPosition() override;

    // Registers/clears elevation data used to keep the camera above terrain in both POSE and
    // ORBIT mode. The latest registered provider has priority; earlier providers remain as
    // fallbacks when a layer is removed or has no elevation data at the camera position.
    // Rendering layers register before loading tiles and unregister on removal.
    // Owner identity makes repeated registration idempotent and supports multiple layers.
    void setDepthRenderingRequired(const void *owner, bool required);

    void setTerrainElevationProvider(const std::shared_ptr<Tiled2dMapElevationProvider> &provider);
    void clearTerrainElevationProvider(const std::shared_ptr<Tiled2dMapElevationProvider> &provider);

    void setMinimumTerrainClearanceMeters(double meters);

    void setCustomViewMatrix(const std::vector<float> &viewMatrix) override;

    void clearCustomViewMatrix() override;

    void setCustomProjectionMatrix(const std::vector<float> &projectionMatrix) override;

    void clearCustomProjectionMatrix() override;

    std::shared_ptr<MapCameraInterface> asMapCameraInterface() override;

    void notifyListenerBoundsChange() override;

    void computeEllipseCoefficients(std::vector<double>& coefficients);

    // Column-major shader data: ray X/Y/constant terms, then the eye in unit-sphere coordinates.
    // Build rays relative to the camera origin in double precision before uploading floats.
    bool computeSphereEffectCoefficients(std::vector<float> &coefficients);

    bool coordIsFarAwayFromFocusPoint(const ::Coord &coord);

    void setPoseCameraState(const ::Coord &position, float yawDegrees, float pitchDegrees, float rollDegrees,
                            float verticalFovDegrees, const std::vector<float> *projectionMatrix);

    Vec2F screenPosFromCartesianCoord(const Vec3D &coord, const Vec2I &sizeViewport);

    struct PoseCameraState {
        Coord position = Coord(CoordinateSystemIdentifiers::EPSG4326(), 0.0, 0.0, 0.0);
        float yawDegrees = 0.0f;
        float pitchDegrees = 0.0f;
        float rollDegrees = 0.0f;
        float verticalFovDegrees = 60.0f;
    };

    Coord getPoseSurfacePosition() const;

    Coord getPoseCenterPosition(const Vec2I &sizeViewport);

    double getPoseDerivedZoom(const Vec2I &sizeViewport);

    RectCoord getPoseRectFromViewport(const Vec2I &sizeViewport, float insetLeft, float insetTop, float insetRight, float insetBottom);

    Vec3D cartesianFromCoord(const Coord &coord) const;

    Vec3D rotateVectorAroundAxis(const Vec3D &vector, const Vec3D &axis, double degrees) const;

    void getPoseBasis(const Coord &coord, Vec3D &east, Vec3D &north, Vec3D &up) const;

    Coord coordFromScreenPosition(const std::vector<double> &inverseVPMatrix, const ::Vec2F &posScreen, const Vec3D &origin,
                                  double sphereRadius);

    // Converts an absolute cartesian position (unit-sphere-radius units, i.e. 1.0 == surface)
    // into a geographic Coord (lon/lat degrees, altitude in meters above the ellipsoid).
    // Mirrors the lon/lat extraction in coordFromScreenPosition, but normalizes by the
    // vector's own length first -- that function assumes a near-unit-length input (a screen
    // ray hitting close to the surface), which doesn't hold for a camera eye position that
    // can be far above the ground.
    static Coord geographicFromCartesian(const Vec3D &absoluteCartesian);

    // Terrain elevation in meters above the ellipsoid at the given geographic coordinate, or
    // nullopt if no terrain elevation provider is set or no covering tile is loaded yet.
    std::optional<double> terrainElevationMeters(const Coord &geoPos) const;

    // Changes when providers or their loaded DEM tiles change.
    uint64_t terrainElevationRevision() override;
    uint64_t terrainElevationDatasetRevision();

    // Snapshot in provider-priority order, retaining the already decoded DEM grids.
    std::vector<ElevationTileReference> terrainElevationTiles() const;
    std::shared_ptr<TerrainElevationReader> terrainElevationReader() const override;

    // Pick once per gesture from loaded DEMs; fall back to the ellipsoid when data is missing.
    Coord gestureAnchorFromScreenPosition(const Vec2F &screenPosition);
    // Pick loaded terrain at the given screen position, optionally above eye level.
    std::optional<Coord> terrainFromScreenPosition(const Vec2F &screenPosition, bool includeAboveEye) override;

    // Preserve the picked altitude as well as lon/lat while the finger midpoint moves.
    void anchorGestureAtScreenPosition(const Coord &anchor, const Vec2F &screenPosition);

    // Clamps poseCameraState.position.z up to the local terrain height + clearance. Returns
    // true if it changed the position (the caller may need to notify listeners).
    bool clampPoseAltitudeToTerrain();
    // Moves the smoothed terrain height under the orbit focus towards the current DEM sample.
    void updateOrbitFocusTerrain();
    // Height the orbit focus is lifted to; nullopt keeps the focus at its own altitude.
    std::optional<double> orbitFocusLiftMeters() const;

    protected:
    virtual ::Coord coordFromScreenPosition(const std::vector<double> &inverseVPMatrix, const ::Vec2F &posScreen);

    virtual ::Coord coordFromScreenPosition(const std::vector<double> &inverseVPMatrix, const ::Vec2F &posScreen,
                                            const Vec3D &origin);

    Vec2F screenPosFromCartesianCoord(const Vec4D &coord, const Vec2I &sizeViewport);

    void updateZoom(double zoom);
    double clampedOrbitZoom(double value);
    double clampedOrbitPitch(double value);

    virtual void setupInertia();

    double getCameraDistance(Vec2I sizeViewport, double zoom);
    double getCameraFieldOfView();
    double getCameraVerticalDisplacement();
    double getCameraPitch();

    Vec2F calculateDistance(double latTopLeft, double lonTopLeft, double latBottomRight, double lonBottomRight);
    double haversineDistance(double lat1, double lon1, double lat2, double lon2);
    double zoomForMeterWidth(Vec2I sizeViewport, Vec2F sizeMeters);

    std::recursive_mutex listenerMutex;
    std::set<std::shared_ptr<MapCameraListenerInterface>> listeners;
    std::recursive_mutex trackedCoordinateMutex;
    std::vector<std::weak_ptr<TrackedCoordinate>> trackedCoordinates;

    std::shared_ptr<MapInterface> mapInterface;
    std::shared_ptr<CoordinateConversionHelperInterface> conversionHelper;
    MapCoordinateSystem mapCoordinateSystem;
    bool mapSystemRtl;
    bool mapSystemTtb;
    float screenDensityPpi;
    double screenPixelAsRealMeterFactor;

    Coord focusPointPosition;
    double cameraVerticalDisplacement = 0.0;
    double cameraPitch = 0; // looking up or down
    std::optional<float> minPitchDegrees;
    std::optional<float> maxPitchDegrees;
    std::optional<float> orbitVerticalFieldOfView;
    double fieldOfView = 10.0f;

    double zoom;
    double angle = 0;
    double tempAngle = 0;
    bool isRotationThresholdReached = false;
    bool rotationPossible = true;
    double startZoom = 0;

    double paddingLeft = 0;
    double paddingTop = 0;
    double paddingRight = 0;
    double paddingBottom = 0;

    double zoomMin = 10000000;
    double zoomMax = 10000;

    RectCoord bounds;

    std::optional<RectCoord> lastVpBounds = std::nullopt;
    std::optional<double> lastVpRotation = std::nullopt;
    std::optional<double> lastVpZoom = std::nullopt;
    std::optional<Vec3D> lastCameraPosition = std::nullopt;
    // Eye and terrain under it as last published to the listeners (tile selection). computeMatrices
    // flags a notification whenever the fresh values drift from them without camera input.
    std::optional<Vec3D> publishedCameraPosition = std::nullopt;
    std::optional<double> publishedEyeTerrainMeters = std::nullopt;
    LogarithmicDepthSettings logarithmicDepthSettings = LogarithmicDepthSettings(false, 1.0, 2.0);

    bool cameraFrozen = false;

    struct CameraConfiguration {
        bool rotationEnabled = true;
        bool doubleClickZoomEnabled = true;
        bool twoFingerZoomEnabled = true;
        bool moveEnabled = true;
        bool snapToNorthEnabled = true;
        bool boundsRestrictWholeVisibleRect = false;
    };

    int64_t currentDragTimestamp = 0;
    Vec2F currentDragVelocity = {0, 0};

    std::optional<MapCameraInertia> inertia;
    void inertiaStep();

    CameraConfiguration config;

    enum ListenerType { BOUNDS = 1, ROTATION = 1 << 1, MAP_INTERACTION = 1 << 2 };

    void notifyListeners(const int &listenerType);
    void notifyTrackedCoordinates();

    float valueForZoom(const CameraInterpolation &interpolator, double zoom);

    // MARK: Animations

    std::recursive_mutex animationMutex;
    std::shared_ptr<CoordAnimation> coordAnimation;
    std::shared_ptr<DoubleAnimation> zoomAnimation;
    std::shared_ptr<DoubleAnimation> rotationAnimation;
    std::shared_ptr<DoubleAnimation> pitchAnimation;
    std::shared_ptr<DoubleAnimation> verticalDisplacementAnimation;

    std::tuple<Coord, double> getBoundsCorrectedCoords(const Coord &position, double zoom);

    RectCoord getPaddingCorrectedBounds(double zoom);
    Coord adjustCoordForPadding(const Coord &coords, double targetZoom);

    void clampCenterToPaddingCorrectedBounds();

    RectCoord getRectFromViewport(const Vec2I &sizeViewport, const Coord &center);

    bool coordIsOnFrontHalfOfGlobe(Coord coord);

    Vec4D convertToCartesianCoordinates(const Coord &coord) const;
    Vec4D projectedPoint(const Vec4D &point) const;

    mutable std::recursive_mutex paramMutex;
    std::recursive_mutex matrixMutex;

    std::vector<float> vpMatrix = std::vector<float>(16, 0.0);
    std::vector<double> vpMatrixD = std::vector<double>(16, 0.0);
    std::vector<double> inverseVPMatrix = std::vector<double>(16, 0.0);
    std::vector<float> viewMatrix = std::vector<float>(16, 0.0);
    std::vector<float> projectionMatrix = std::vector<float>(16, 0.0);

    ::MapCamera3dMode cameraMode = ::MapCamera3dMode::ORBIT;
    PoseCameraState poseCameraState;
    std::set<const void *> depthRenderingOwners;
    std::vector<std::shared_ptr<Tiled2dMapElevationProvider>> terrainElevationProviders;
    uint64_t terrainElevationProvidersRevision = 0;
    // getZoom is called by every vector tile; sample the local elevation once per pose/revision.
    std::optional<Coord> poseZoomElevationPosition;
    uint64_t poseZoomElevationRevision = 0;
    double poseZoomElevationMeters = 0.0;
    double minimumClearanceMeters = 20.0;
    // Smoothed terrain elevation under the orbit focus (depth-rendered terrain only), so zoom
    // measures the distance to the visible ground instead of to sea level.
    std::optional<double> orbitFocusTerrainMeters;
    int64_t orbitFocusTerrainUpdateMicros = 0;
    // Last DEM sample under the orbit focus, re-queried only when the focus longitude/latitude or
    // terrainElevationRevision() changes (same pattern as poseZoomElevation*).
    std::optional<Coord> orbitFocusTerrainSamplePosition;
    uint64_t orbitFocusTerrainSampleRevision = 0;
    std::optional<double> orbitFocusTerrainSampleMeters;
    // DEM source of orbitFocusTerrainSampleMeters: provider priority (0 = highest) and DEM zoom.
    // Under an unchanged focus and dataset, a resample is only accepted from equally fine or finer
    // data. The lift moves the eye, which changes the DEM tile selection; accepting the coarser
    // fallback after the finer tile is dropped would move the lift back and reload that tile,
    // alternating the focus altitude forever.
    struct OrbitFocusTerrainSampleSource {
        size_t providerPriority;
        int32_t zoomIdentifier;
    };
    std::optional<OrbitFocusTerrainSampleSource> orbitFocusTerrainSampleSource;
    uint64_t orbitFocusTerrainSampleDatasetRevision = 0;
    // Time constant of the focus height smoothing; hides DEM refinements and ridges while panning.
    static constexpr double orbitFocusTerrainSmoothingSeconds = 0.2;
    // camera altitude above the ellipsoid beyond which terrain-collision checks are skipped
    static constexpr double terrainActivationAltitudeMeters = 8900.0;
    std::atomic<bool> eyeStateNotifyPending = false;
    // DEM revision the pose tile selection last saw, and when, to re-select at most every 250 ms.
    uint64_t notifiedPoseTerrainRevision = 0;
    int64_t poseTerrainNotifyMicros = 0;
    std::atomic<bool> depthRenderingNotifyPending = false;

    bool customViewMatrixEnabled = false;
    std::vector<double> customViewMatrix = std::vector<double>(16, 0.0);
    bool customProjectionMatrixEnabled = false;
    bool customProjectionMatrixIsPoseScoped = false;
    std::vector<double> customProjectionMatrix = std::vector<double>(16, 0.0);
    Vec3D cameraPosition = Vec3D(0.0, 0.0, 0.0);
    Vec3D origin;
    float verticalFov;
    float horizontalFov;
    bool validVpMatrix = false;
    double lastScalingFactor = 0.0;
    Vec2I lastViewportSize{0, 0};


    bool reverseLongitudeRotation = false;
    std::optional<::Vec2F> lastOnTouchDownPoint;
    std::optional<::Vec2F> initialTouchDownPoint;
    std::optional<Coord> lastOnTouchDownFocusCoord;
    std::optional<Coord> lastOnTouchDownCoord;
    std::optional<Coord> oneFingerTerrainAnchor;
    std::optional<Vec2F> lastTwoFingerScreenCenter;
    std::optional<Coord> lastOnMoveCoord;
    std::vector<double> lastOnTouchDownInverseVPMatrix;
    Vec3D lastOnTouchDownVPOrigin = Vec3D(0.0, 0.0, 0.0);

    Camera3dConfig cameraZoomConfig;

};
