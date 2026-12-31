// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Room (playspace) calibration for the SteamVR driver: the room transform, captures and files.
 *
 * Frames, all right handed, Y up (gravity aligned), -Z forward, meters:
 *  - raw:  the poses the driver computes (tracking origin offset applied). For the PS VR2 its origin is wherever the
 *          head was at power on, so it changes every session. It is level: the headset's SLAM is gravity aligned.
 *  - room: a frame fixed to the physical room, saved across sessions. Its floor is y = 0. SteamVR's universe 2 is
 *          set up in this frame, so the boundary drawn in Room Setup stays where it was drawn.
 *
 * T_room_raw (p_room = R * p_raw + t, R a rotation about Y only) is sent to SteamVR as each device's
 * qWorldFromDriverRotation / vecWorldFromDriverTranslation, the same value for the headset and both controllers,
 * so it is applied exactly once and the devices can't separate.
 *
 * A capture is a controller resting on the floor: its lowest point gives the floor height and its position and heading
 * give the anchor. The first capture defines the room frame (floor to y = 0, no turn or shift); later captures, with
 * the controller in the same place pointing the same way, recover T_room_raw for the new session.
 *
 * @ingroup st_ovrn
 */

#pragma once

#include "xrt/xrt_defines.h"

#include <string>
#include <vector>


//! A position and a heading (rotation about +Y, radians, 0 = facing -Z, positive turns left).
struct ovrd_room_yaw_pose
{
	struct xrt_vec3 position;
	float yaw;
};

//! p_room = rotation * p_raw + translation, rotation about Y only.
struct ovrd_room_transform
{
	struct xrt_quat rotation;
	struct xrt_vec3 translation;
};

/*!
 * Which controller axis gives a capture's heading. A Sense controller put down usually rests on its ring with the
 * grip's forward axis pointing up (recorded rests: world up = (0, 0.27, -0.96) in the grip frame), so the heading
 * comes from whichever axis lies most level at the first capture, and later captures use the same one.
 */
enum ovrd_room_heading_axis
{
	OVRD_ROOM_AXIS_FORWARD = 0, //!< grip -Z
	OVRD_ROOM_AXIS_UP = 1,      //!< grip +Y
	OVRD_ROOM_AXIS_RIGHT = 2,   //!< grip +X
};

//! The saved room: where the anchor capture lies in the room frame.
struct ovrd_room_anchor
{
	struct ovrd_room_yaw_pose anchor; //!< In the room frame, position.y = 0 (on the floor).
	enum ovrd_room_heading_axis axis; //!< The controller axis the anchor's heading was measured with.
	int64_t created_unix_s;
	int64_t updated_unix_s;
	uint32_t captures;
};

//! Identity transform.
struct ovrd_room_transform
ovrd_room_transform_identity(void);

//! A rotation of @p yaw radians about +Y.
struct xrt_quat
ovrd_room_quat_from_yaw(float yaw);

/*!
 * Heading of an orientation: the yaw of its -Z axis projected on the floor. NAN if that axis is within ~30 degrees
 * of vertical (no reliable heading).
 */
float
ovrd_room_heading(const struct xrt_quat &orientation);

//! The same for another axis of the orientation (the yaw of where that axis points, projected on the floor).
float
ovrd_room_heading_of_axis(const struct xrt_quat &orientation, enum ovrd_room_heading_axis axis);

//! The axis of @p orientation that lies most level (for the first capture).
enum ovrd_room_heading_axis
ovrd_room_most_level_axis(const struct xrt_quat &orientation);

//! Transform a point.
struct xrt_vec3
ovrd_room_apply(const struct ovrd_room_transform &T, const struct xrt_vec3 &p);

//! Inverse transform.
struct ovrd_room_transform
ovrd_room_invert(const struct ovrd_room_transform &T);

//! a * b (apply b first).
struct ovrd_room_transform
ovrd_room_compose(const struct ovrd_room_transform &a, const struct ovrd_room_transform &b);

/*!
 * T_room_raw from a capture in the raw frame (position.y = floor height in raw) and a saved anchor. With no saved
 * anchor (@p saved == nullptr) the room frame is the raw frame lowered to the floor, and @p out_anchor gets the
 * capture expressed in it; with one, the capture is matched to it and @p out_anchor gets the saved anchor.
 */
struct ovrd_room_transform
ovrd_room_transform_from_capture(const struct ovrd_room_yaw_pose &capture_raw,
                                 const struct ovrd_room_yaw_pose *saved,
                                 struct ovrd_room_yaw_pose *out_anchor);

//! Lowest point (min y) of an outline (points in the grip frame) placed at @p grip in the raw frame.
float
ovrd_room_lowest_point(const struct xrt_pose &grip, const struct xrt_vec3 *outline, size_t count, float radius_m);


/*
 *
 * The capture gesture.
 *
 */

/*!
 * The floor capture: Create held while the controller lies still. Fed once per controller frame; separate from the
 * SteamVR glue so recorded runs can be replayed through it (psvr2-test/analysis/harness/capture_replay.cpp).
 */
class OvrdRoomCapture
{
public:
	//! Hold this long with the controller still.
	static constexpr int64_t HOLD_NS = 2500LL * 1000 * 1000;
	//! The controller may drift this much (m) during the hold, and turn this fast (rad/s).
	static constexpr float MAX_DRIFT_M = 0.01f;
	static constexpr float MAX_ANGULAR_SPEED = 0.2f;
	//! The floor must be at least this far below the head (m): the controller is on the floor, not a table or lap.
	static constexpr float MIN_BELOW_HEAD_M = 0.5f;
	//! No capture this soon after the headset's tracking re-originated (resets come in bursts while it settles).
	static constexpr int64_t AFTER_RESET_NS = 5000LL * 1000 * 1000;

	enum class Result
	{
		NONE,
		CAPTURED,
		REJECTED,
	};

	/*!
	 * One frame. @p grip is the grip pose in the raw frame, @p outline the controller outline in the grip frame,
	 * @p head the head's raw position (nullptr if unknown), @p last_reset_ns when the headset's tracking last
	 * re-originated (0 never), @p axis the saved room's heading axis or nullptr for a first capture. Messages for the
	 * log (restarts, cancels, rejections) are appended to @p out_log.
	 */
	Result
	feed(bool held,
	     const struct xrt_space_relation &grip,
	     const struct xrt_vec3 *outline,
	     size_t outline_count,
	     float outline_radius,
	     const struct xrt_vec3 *head,
	     int64_t last_reset_ns,
	     const enum ovrd_room_heading_axis *axis,
	     int64_t now_ns,
	     std::string *out_log);

	//! After CAPTURED: the capture in the raw frame (position.y = the floor) and the axis its heading used.
	struct ovrd_room_yaw_pose
	captured() const
	{
		return m_result;
	}
	enum ovrd_room_heading_axis
	captured_axis() const
	{
		return m_axis;
	}
	//! After CAPTURED: the floor's depth below the head (m).
	float
	captured_below_head() const
	{
		return m_below_head;
	}

private:
	void
	restart(const struct xrt_space_relation &grip, const enum ovrd_room_heading_axis *axis, int64_t now_ns);

	enum ovrd_room_heading_axis m_axis = OVRD_ROOM_AXIS_FORWARD;
	bool m_active = false;
	bool m_done = false;
	bool m_complained = false;
	int64_t m_start_ns = 0;
	struct xrt_vec3 m_start = {0, 0, 0};
	uint32_t m_samples = 0;
	uint32_t m_heading_samples = 0;
	double m_sum_lowest = 0, m_sum_x = 0, m_sum_z = 0, m_sum_sin = 0, m_sum_cos = 0;
	struct ovrd_room_yaw_pose m_result = {{0, 0, 0}, 0};
	float m_below_head = 0;
};


/*
 *
 * Files.
 *
 */

//! SteamVR's chaperone file, from ~/.config/openvr/openvrpaths.vrpath ("config"[0]). Empty if not found.
std::string
ovrd_room_chaperone_path(void);

/*!
 * Prepare SteamVR's chaperone file before SteamVR reads it (atomically, never touching other universes):
 *  - universe 3 (this session's unanchored frame) is reset to the plain origin with a @p session_size square play area
 *    (no bounds if 0), floor 1.6 m below the head at power on; anything saved in it last session is meaningless now.
 *  - universe 2 (the room) gets the plain origin only if it has no entry yet, so Room Setup has a calibrated frame
 *    to draw in (without one SteamVR logs "Failed to update shared data" and Room Setup shows the devices as Off).
 * @p out_has_room is set when universe 2 already has a drawn room (a play area or collision bounds).
 */
/*!
 * @p room_size > 0: the room (universe 2) gets a square play area of that size from the driver, as ALVR gives SteamVR
 * a rectangle instead of using Room Setup, unless a room was drawn there in Room Setup (a drawn room is never
 * replaced). The driver's rectangle is marked ("monado_rectangle") so a new size replaces it.
 */
/*!
 * @p room_universe / @p session_universe: the universe ids to use (SteamVR stores them as strings). The old plugin
 * keeps 2 and 3 in SteamVR's own file; the PS VR2 driver uses its own ids in its own file
 * (Prop_DriverProvidedChaperonePath_String). The file's folder is created if missing.
 */
bool
ovrd_room_prepare_chaperone(const std::string &path,
                            float session_size,
                            bool *out_has_room,
                            std::string *out_error,
                            float room_size = 0.0f,
                            const char *room_universe = "2",
                            const char *session_universe = "3");

/*!
 * Copy a room drawn in Room Setup in universe @p universe of the chaperone file @p from into the same universe of
 * @p to (SteamVR's own file), atomically and never over a concurrent SteamVR write. Nothing is copied when @p from has
 * no drawn room there (the driver's rectangle doesn't count) or @p to already has one (it is never replaced); other
 * universes of @p to are untouched. Returns true when a room was copied; @p out_note says what happened.
 */
bool
ovrd_room_migrate_universe(const std::string &from, const std::string &to, const char *universe, std::string *out_note);

/*!
 * Move a room drawn in Room Setup in universe @p from_universe of SteamVR's chaperone file @p path into
 * @p to_universe (replacing what is there), for a session room that becomes the saved room when the floor capture
 * anchors it. The anchoring moves every pose by @p shift (no turn: a new room frame is the raw frame with the floor
 * moved), so the origins' translations move by -@p shift and the walls stay where they were drawn. SteamVR's
 * origins map tracking to origin as p_origin = R(yaw) (p + translation) (checked against the 2026-11-19 room and head
 * path), so a shift without a turn changes only the translation. Atomic, never over a concurrent SteamVR write.
 * Returns true when moved; @p out_note says what happened.
 */
bool
ovrd_room_move_universe(const std::string &path,
                        const char *from_universe,
                        const char *to_universe,
                        const struct xrt_vec3 &shift,
                        float default_size,
                        std::string *out_note);

/*!
 * Whether universe @p universe of the chaperone file holds a room drawn in Room Setup: a play area or walls that are
 * neither the driver's rectangle nor the default square of @p default_size the session universe starts with (compared
 * by geometry: SteamVR drops the driver's own keys when it rewrites the file). @p default_size 0: no default square.
 * ovrd_room_move_universe moves only such a room.
 */
bool
ovrd_room_universe_drawn(const std::string &path, const char *universe, float default_size);

/*!
 * One universe of a chaperone file as SteamVR uses it, and what is wrong with it. collision_bounds are quads of four
 * points (bottom, top, top, bottom: SteamVR's own files) relative to the setup-standing origin, which is the standing
 * origin when there is no setup_standing2; the floor is y = 0 there.
 */
struct ovrd_room_universe_info
{
	bool found = false;
	float play_width = 0, play_depth = 0; //!< play_area, 0 0 if none
	size_t walls = 0;                     //!< collision_bounds quads
	float perimeter_m = 0;                //!< length of the boundary on the floor
	float area_m2 = 0;                    //!< floor area inside the boundary (0 if not a closed polygon)
	int winding = 0;                      //!< +1 counter-clockwise, -1 clockwise seen from above (+Y), 0 unknown
	bool has_standing = false;
	struct ovrd_room_yaw_pose standing = {{0, 0, 0}, 0}; //!< translation, yaw (radians) of the standing origin
	bool has_setup_standing = false;                      //!< setup_standing2 present
	std::string time;                                     //!< "time" as SteamVR wrote it
	std::vector<std::string> issues;                      //!< empty: valid
};

/*!
 * Check one universe entry (its JSON text): quads well formed (4 finite points, vertical, bottom on the floor, top
 * above it), walls joined end to start and closed, no zero-length wall or repeated corner, the boundary not crossing
 * itself, the play area inside it, standing/seated finite. False only if @p universe_json isn't a universe object.
 */
bool
ovrd_room_check_universe(const std::string &universe_json, struct ovrd_room_universe_info *out);

//! Where a playspace's walls stand on the floor, for how close someone is to them.
struct ovrd_room_walls
{
	bool known = false;                     //!< false: the playspace couldn't be read, or has a wall that can't
	struct ovrd_room_yaw_pose origin = {{0, 0, 0}, 0}; //!< the walls are relative to it
	std::vector<struct xrt_vec2> ends;      //!< x, z: two for each wall
};

//! The walls of @p universe_json, as SteamVR gets it from the driver.
struct ovrd_room_walls
ovrd_room_read_walls(const std::string &universe_json);

//! Whether @p p (the tracking frame, as poses are handed to SteamVR) is within @p distance of a wall, or outside them.
bool
ovrd_room_at_walls(const struct ovrd_room_walls &walls, const struct xrt_vec3 &p, float distance);

//! The same for universe @p id of the chaperone file at @p path (out->found false if it has no such universe).
bool
ovrd_room_read_universe(const std::string &path, const char *id, struct ovrd_room_universe_info *out);

//! Load the saved room, false if missing or invalid (version, finite numbers).
bool
ovrd_room_load(const std::string &path, struct ovrd_room_anchor *out);

//! Save the room atomically (temporary file, fsync, rename).
bool
ovrd_room_save(const std::string &path, const struct ovrd_room_anchor &room);


/*
 *
 * The playspace as the Steam Frame's PC driver hands it over (driver_vrlink.so, SteamVR 2.19, 2026-12-02): the whole
 * universe as JSON in Prop_DriverProvidedChaperoneJson_String plus its id in Prop_CurrentUniverseId_Uint64, already
 * placed in this session's tracking frame; poses are not moved. A universe keeps its walls and play area relative to
 * its origins (standing, seated, setup_standing2: translation + yaw in the tracking frame), so placing it somewhere
 * else only changes the origins.
 *
 */

/*!
 * Universe @p universe_json (one entry of a chaperone file's "universes") moved by @p T (a turn about +Y, then a shift,
 * in the tracking frame). An origin in SteamVR's universe JSON is {translation t, yaw a} with a point q relative to it
 * at R_y(a) q - t in the tracking frame: t is the shift from the tracking frame to the origin, minus its position
 * (handing over t = +0.5 put SteamVR's origin at x = -0.5, 2026-12-02 14:01; its path matrix is [R_y(-a) | R_y(-a) t]).
 * So moving by T = (R, p) gives t' = R t - p and a' = a + turn; walls and play area stay as they are (relative to the
 * origins). @p id replaces the universe id (nullptr: keep). Empty if the JSON isn't a universe object.
 */
std::string
ovrd_room_universe_placed(const std::string &universe_json, const struct ovrd_room_transform &T, const char *id);

//! A universe with a @p size m square play area around the origin (0: no walls), as the driver's default.
std::string
ovrd_room_square_universe(const char *id, float size);

//! From the middle of the default playspace to each of its walls, m.
constexpr float OVRD_ROOM_DEFAULT_WALLS_M = 10.0f;

/*!
 * The default playspace until the saved one is recognised: the same square play area, its walls OVRD_ROOM_DEFAULT_WALLS_M
 * away on every side. SteamVR shows its camera when the user is outside the walls it has
 * (camera/enableCameraForCollisionBounds), however Room View is set, and the middle is wherever the headset began: walls
 * around the play area kept its camera up in place of its sky (2026-12-04 01:44:11, head 1.76 m from the middle). None at
 * all, and SteamVR can't save a floor height: "Unable to parse perimeter" (2026-12-30 21:18:02). Games get the play area.
 */
std::string
ovrd_room_default_universe(const char *id, float size);

//! Whether these are the default playspace's walls, by their size: no room of a headset on a cable is that large.
bool
ovrd_room_is_default(const std::string &universe_json);

//! Universe @p universe_json with its floor at height @p floor_y of the tracking frame, all its origins moved by the same.
std::string
ovrd_room_universe_at_floor(const std::string &universe_json, float floor_y);

/*!
 * Whether two universes are the same playspace: the same keys and numbers within @p tolerance (walls, play area,
 * origins, yaw; -pi and pi are one yaw), "time" and "universeID" ignored. A playspace read back from SteamVR's paths
 * comes with float rounding and a universe id of its own, and must not count as a new one.
 */
bool
ovrd_room_universes_match(const std::string &a_json, const std::string &b_json, double tolerance = 1e-3);

/*!
 * A universe from SteamVR's playspace paths (kept there when a driver provides the chaperone): @p standing and
 * @p seated (nullptr: as standing) the origins as SteamVR's 3x4 row-major path matrices ([R_y(-yaw) | R_y(-yaw) t] for
 * an origin at translation t, turned by yaw; measured 2026-12-02), @p play_area
 * width and depth (nullptr: none), @p perimeter the walls' floor corners as x, z pairs relative to the standing
 * origin (closed; each pair of neighbours becomes a wall floor to 2.43 m, as SteamVR stores walls). @p quads, if
 * not empty, are the walls as they are (12 floats each: four corners x y z), and @p perimeter_xz is ignored.
 * @p setup_standing (nullptr: none), the play area's centre when the driver gives the standing origin (OpenVR driver
 * docs, "Chaperone"), becomes "setup_standing2".
 */
std::string
ovrd_room_universe_from_paths(const char *id,
                              const float standing[12],
                              const float *seated,
                              const float *play_area,
                              const std::vector<float> &perimeter_xz,
                              const std::vector<float> &quads = {},
                              const float *setup_standing = nullptr);

/*!
 * Universe @p universe_json with its standing origin set to its setup-standing origin, the walls unchanged, no separate
 * setup-standing origin. After a Playspace Setup commit with a driver-given standing origin, SteamVR's walls are
 * relative to the setup-standing origin (2026-12-02 15:35/15:36: placed that way they lie 10 cm, the brush radius,
 * outside the user's laser trace on both commits; relative to the standing origin 0.5-1.3 m off), but SteamVR shows
 * them relative to the standing origin: turned and moved (the user's "worst result"). With the two origins the same,
 * shown and stored agree. Unchanged (copy) without a setup-standing origin; empty if unreadable.
 */
std::string
ovrd_room_universe_recentred(const std::string &universe_json);

//! The largest rectangle inside a floor outline (ovrd_room_largest_box).
struct ovrd_room_box
{
	bool found = false;
	float width = 0, depth = 0; //!< along the box's x and z axes, m
	float centre_x = 0, centre_z = 0;
	float turn = 0; //!< the box's x axis is R_y(turn) x (radians, -pi/4..pi/4)
};

/*!
 * The largest rectangle that lies wholly inside the closed floor outline @p xz (x, z pairs, even-odd inside), at least
 * 1 m a side as SteamVR's own (none found if there's no room for one), any angle: 1 degree steps, 2 cm cells, each cell at least its half diagonal from the outline (guaranteed inside, up to
 * 2 cm smaller than exact). Of the two ways to name its sides, the one turned least (|turn| <= 45 degrees).
 */
struct ovrd_room_box
ovrd_room_largest_box(const std::vector<float> &xz);

/*!
 * Universe @p universe_json with SteamVR's play area replaced by the largest rectangle inside its walls: SteamVR's
 * Playspace Setup makes the play area the largest rectangle centred on the head where drawing started, turned as the
 * head faced, at least 1 m a side (all 8 commits of 2026-12-02), so a long room drawn at an angle got a 1 x 1 m square
 * (P8: 1.00 m2 of a 3.07 m2 boundary; the fitted box 2.28 x 1.14 m). SteamVR centres the play area on the standing
 * origin, so that moves to the box's centre and turns with it; the walls are re-expressed around it and stay where
 * they are in the tracking frame. Unchanged (copy) when the box isn't larger than SteamVR's play area (an open stroke:
 * a strip has no room for one); @p out_box (may be nullptr) gets the box found. Empty if unreadable.
 */
std::string
ovrd_room_universe_boxed(const std::string &universe_json, struct ovrd_room_box *out_box = nullptr);

//! A chaperone_info document (version 5) with the one universe @p universe_json, for the JSON property.
std::string
ovrd_room_chaperone_document(const std::string &universe_json);

//! The saved playspace: the universe JSON in the frame it was drawn in. False if missing or invalid.
bool
ovrd_room_load_playspace(const std::string &path, std::string *out_universe_json);

//! Save the playspace atomically; @p frame says which frame it is in (for the file's readers).
bool
ovrd_room_save_playspace(const std::string &path, const std::string &universe_json, const char *frame);
