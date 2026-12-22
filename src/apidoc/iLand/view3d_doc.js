/**
The `View3D` global object provides programmatic control over iLand's real-time OpenGL 4.5 3D landscape
viewer (`libforest3d`). It is available in the iLand desktop GUI (Linux and Windows) when compiled with
3D support and configured with a `trees.pak` asset pack. In headless `ilandc` runs or builds without
3D support, `View3D` is still defined as a safe no-op object with `View3D.available === false` so the
same simulation scripts run unchanged across desktop and HPC environments.

All spatial coordinates passed to and returned by `View3D` use standard iLand metric coordinates
(`x` East, `y` North, matching `Tree.x`, `Tree.y`, and `Globals.setViewport`), with heights expressed
either as elevation above sea level (`z`) or meters above local DEM ground (`agl`).

@module iLand
@class View3D
*/
View3D = {

/**
Returns `true` if the 3D renderer is compiled in and a valid `trees.pak` asset pack is configured.
Always `false` in headless `ilandc`.

@property available
@type Boolean
@readOnly
*/

/**
Returns the current 3D camera state in iLand metric coordinates:
`{ x, y, z, agl, targetX, targetY, targetZ, distance, yaw, pitch, fov }`.

@property camera
@type Object
@readOnly
*/

/**
Returns an object containing the current 3D rendering layers, tree filter, coloring, overlay, and
atmosphere/lighting options.

@property options
@type Object
@readOnly
*/

/**
Forces an immediate rebuild and GPU upload of the 3D scene from the live iLand simulation state.

@method sync
*/

/**
Switches the iLand main window to the `3D View` tab.

@method activate
*/

/**
Sets camera eye position and look-at target using absolute elevations `z` and `targetZ` (m MSL).

@method setCamera
@param {Number} x Camera easting (m).
@param {Number} y Camera northing (m).
@param {Number} z Camera elevation (m MSL).
@param {Number} targetX Target easting (m).
@param {Number} targetY Target northing (m).
@param {Number} targetZ Target elevation (m MSL).
@param {Number} [fov] Optional vertical field of view in degrees (20..100).
*/

/**
Sets camera eye position and look-at target using heights above local DEM ground (`agl`, `targetAgl`).

@method setCameraAGL
@param {Number} x Camera easting (m).
@param {Number} y Camera northing (m).
@param {Number} agl Camera height above ground (m).
@param {Number} targetX Target easting (m).
@param {Number} targetY Target northing (m).
@param {Number} targetAgl Target height above ground (m).
@param {Number} [fov] Optional vertical field of view in degrees.
*/

/**
Positions the camera on a sphere around `(targetX, targetY, targetAgl)`.

@method setOrbit
@param {Number} targetX Target easting (m).
@param {Number} targetY Target northing (m).
@param {Number} targetAgl Target height above local DEM ground (m).
@param {Number} distance Orbit distance in meters.
@param {Number} yawDeg Azimuth angle in degrees.
@param {Number} pitchDeg Elevation pitch angle in degrees (-85..85).
@param {Number} [fov] Optional vertical field of view in degrees.
*/

/**
Centers the 3D orbit camera on the bounding box of stand `standId` from the active stand grid.

@method lookAtStand
@param {Number} standId Stand polygon ID.
@param {Number} [distance] Optional orbit distance (m); auto-fit to stand diagonal if omitted.
@param {Number} [yawDeg=35] Orbit azimuth angle (degrees).
@param {Number} [pitchDeg=30] Orbit elevation angle (degrees).
@return {Boolean} `true` if `standId` exists in the stand grid.
*/

/**
Resets the 3D camera to the default landscape overview framing the full simulation extent.

@method lookAtExtent
*/

/**
Syncs the 3D camera position to frame the region currently shown in the 2D Landscape tab.

@method syncFrom2D
*/

/**
Updates any subset of 3D layer visibility, expression filtering, coloring/tinting, 2D overlay, and
atmosphere/lighting/tone options.

Supported keys include:
- Layers: `trees`, `saplings`, `snags`, `lyingDeadwood`
- Filtering: `filter` (iLand `TreeWrapper` expression), `filterMode` (`"hide"` or `"highlight"`),
  `dimUnselected`, `deadTreeFilter`, `saplingFilter`
- Coloring: `colorMode` (`"natural"`, `"species"`, or `"expression"`), `colorExpression`,
  `colorPalette` (`"viridis"`, `"turbo"`, `"ylgnbu"`, `"rdylgn"`), `tintStrength` (0..1),
  `tintFoliageWeight`, `tintWoodWeight`, `rampAutoRange`, `rampMin`, `rampMax`
- Overlay: `overlay` (`"none"`, `"stands"`, `"height"`, `"lif"`, `"dem"`), `overlayOpacity` (0..1)
- Atmosphere & grading: `sunAzimuth`, `sunElevation`, `dayOfYear`, `windStrength`, `fog`,
  `fogHeightFalloff`, `skyTurbidity`, `sunIntensity`, `ambientIntensity`, `shadows`, `shadowStrength`,
  `ssao`, `ssaoStrength`, `exposure`, `contrast`, `saturation`, `foliageWarmth`, `lodBias`, `forceLod`

@method setOptions
@param {Object} opts Dictionary of option key/value pairs.
*/

/**
Overrides the 3D prototype species mapping for iLand species code `ilandCode` in the current session.

@method setSpeciesMapping
@param {String} ilandCode 4-character iLand species ID (e.g., `"psme"`).
@param {String} pakCode Species code in `trees.pak` (e.g., `"abal"`), or empty string to clear.
@return {Boolean} `true` if `pakCode` exists in the loaded `trees.pak`.
*/

/**
Clears all runtime species mapping overrides applied via `setSpeciesMapping()`.

@method clearSpeciesMappings
*/

/**
Captures a real-time 3D screenshot to PNG (path resolved via `Globals.path()`). Works even when the
`3D View` tab is not currently active.

@method screenshot
@param {String} fileName Destination PNG path.
@param {Number} [width=0] Optional width in pixels (uses viewport width when 0).
@param {Number} [height=0] Optional height in pixels (uses viewport height when 0).
@return {Boolean} `true` on success.
*/

/**
Renders an offline multi-sample high-quality still image to PNG with sub-pixel anti-aliasing, soft
sun-disc shadows, and boosted LOD distances.

@method renderStill
@param {String} fileName Destination PNG path.
@param {Object} [opts] Optional `{ width, height, samples, lodBiasMultiplier, shadowMapSize, sunDiscRadiusDeg }`.
@return {Boolean} `true` on success.
*/

/**
Runs a live orbit fly-around animation or renders a synchronous fly-around MP4 / PNG sequence when
`opts.output` is specified.

@method flyAround
@param {Object} [opts] `{ targetX, targetY, targetAgl, radius, height, pitch, startYaw, endYaw, frames, fps, durationSec, fov, width, imageHeight, output }`.
@return {Boolean} `true` on success.
*/

/**
Plays or exports a Catmull-Rom spline flythrough along an array of `{ time, x, y, agl, targetX, targetY, targetAgl, fov }` keyframes.

@method flyPath
@param {Array} keyframes Array of camera keyframe objects in iLand coordinates.
@param {Object} [opts] Optional `{ frames, fps, width, height, loop, output }`.
@return {Boolean} `true` on success.
*/

/**
Stops any active interactive orbit or spline animation.

@method stopAnimation
*/

/**
Starts an offscreen fixed-resolution MP4 time-lapse recording (encoded via `ffmpeg`).

@method startVideo
@param {String} fileName Destination `.mp4` path (resolved via `Globals.path()`).
@param {Number} [fps=30] Frames per second.
@param {Number} [width=1280] Video width in pixels (rounded to even).
@param {Number} [height=720] Video height in pixels (rounded to even).
@return {Boolean} `true` on success.
*/

/**
Appends the current 3D view as one frame to the active `startVideo()` recording (auto-syncing dirty
simulation state first). Ideal inside `onYearEnd()`.

@method captureVideoFrame
@return {Boolean} `true` on success.
*/

/**
Finalizes and closes the active `startVideo()` MP4 recording.

@method stopVideo
@return {Boolean} `true` if `ffmpeg` exited cleanly.
*/

};
