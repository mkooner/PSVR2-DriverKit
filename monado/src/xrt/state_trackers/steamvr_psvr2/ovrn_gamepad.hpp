// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The two Sense controllers as one ordinary gamepad (Linux uinput), for flat games on Steam's theater screen.
 *
 * Linux gives each Sense controller an input device of its own, and Steam opened them as two gamepads with a guessed
 * layout: a game that reads player one had half the buttons (2026-12-20). Those two are hidden from Steam by the udev rules
 * (udev/70-xrhardware.rules; the driver reads the controllers through hidraw), and this is the one it finds instead, with
 * the layout of an Xbox 360 pad, which every game and Steam know.
 * @ingroup st_ovrn
 */

#pragma once

#include "ovrn_log.hpp"

#ifndef _WIN32
#include <dirent.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace ovrn {
namespace pad {

//! What both controllers' buttons and sticks are now (sticks -1..1, up and right positive; triggers 0..1).
struct Sense
{
	bool cross, circle, square, triangle, l1, r1, l3, r3, create, options;
	float l2, r2, lx, ly, rx, ry;
};

//! What the gamepad reports.
struct State
{
	bool a, b, x, y, lb, rb, ls, rs, back, start;
	int lt, rt;         //!< 0..255
	int lx, ly, rx, ry; //!< -32768..32767, down and right positive (evdev)
	int hat_x, hat_y;   //!< -1, 0, 1, down and right positive
	bool dpad;          //!< L1 and R1 are held for the D-pad: neither they nor the right stick go to the game
	bool lb_wait, rb_wait; //!< still held from the D-pad: not a press until let go

	constexpr bool
	operator==(const State &o) const
	{
		return a == o.a && b == o.b && x == o.x && y == o.y && lb == o.lb && rb == o.rb && ls == o.ls && rs == o.rs &&
		       back == o.back && start == o.start && lt == o.lt && rt == o.rt && lx == o.lx && ly == o.ly && rx == o.rx &&
		       ry == o.ry && hat_x == o.hat_x && hat_y == o.hat_y && dpad == o.dpad && lb_wait == o.lb_wait &&
		       rb_wait == o.rb_wait;
	}
};

constexpr float
limit(float v, float lo, float hi)
{
	return v < lo ? lo : v > hi ? hi : v; // (a NaN passes both; none comes from the controllers' integers)
}

constexpr int
axis(float v)
{
	return (int)(limit(v, -1.0f, 1.0f) * 32767.0f);
}

//! A D-pad direction from the stick: on past half way, off again below 0.4 (it doesn't flicker at the edge).
constexpr int
direction(float v, int was)
{
	const float on = was != 0 ? 0.4f : 0.5f;
	return v > on ? 1 : v < -on ? -1 : 0;
}

//! Nothing is pressed (a stick may rest a little off its middle).
constexpr bool
idle(const Sense &s)
{
	return !s.cross && !s.circle && !s.square && !s.triangle && !s.l1 && !s.r1 && !s.l3 && !s.r3 && !s.create &&
	       !s.options && s.l2 < 0.15f && s.r2 < 0.15f;
}

//! The next state after @p was. The Sense has no D-pad: with L1 and R1 held, the right stick is one.
constexpr State
map(const Sense &s, const State &was)
{
	State o{};
	o.a = s.cross;
	o.b = s.circle;
	o.x = s.square;
	o.y = s.triangle;
	o.ls = s.l3;
	o.rs = s.r3;
	o.back = s.create;
	o.start = s.options;
	o.lt = (int)(limit(s.l2, 0.0f, 1.0f) * 255.0f);
	o.rt = (int)(limit(s.r2, 0.0f, 1.0f) * 255.0f);
	o.lx = axis(s.lx);
	o.ly = -axis(s.ly);
	o.dpad = s.l1 && s.r1;
	if (o.dpad) {
		o.hat_x = direction(s.rx, was.hat_x);
		o.hat_y = -direction(s.ry, was.hat_y);
		o.lb_wait = o.rb_wait = true;
		return o;
	}
	o.lb_wait = was.lb_wait && s.l1;
	o.rb_wait = was.rb_wait && s.r1;
	o.lb = s.l1 && !o.lb_wait;
	o.rb = s.r1 && !o.rb_wait;
	o.rx = axis(s.rx);
	o.ry = -axis(s.ry);
	return o;
}

// The D-pad rules, checked by the compiler.
namespace check {
constexpr Sense
grips(bool l, bool r, float rx, float ry)
{
	Sense s{};
	s.l1 = l;
	s.r1 = r;
	s.rx = rx;
	s.ry = ry;
	return s;
}
constexpr State none{};
constexpr State up = map(grips(true, true, 0.0f, 1.0f), none);
static_assert(up.hat_y == -1 && up.hat_x == 0 && up.ry == 0 && !up.lb && !up.rb, "stick up is D-pad up, and only that");
static_assert(map(grips(true, true, 0.0f, -1.0f), none).hat_y == 1, "down is down");
static_assert(map(grips(true, true, 1.0f, 0.0f), none).hat_x == 1, "right is right");
static_assert(map(grips(true, true, -1.0f, 0.0f), none).hat_x == -1, "left is left");
static_assert(map(grips(true, true, 0.0f, 0.45f), none).hat_y == 0, "not before half way");
static_assert(map(grips(true, true, 0.0f, 0.45f), up).hat_y == -1, "held until well back");
static_assert(!map(grips(true, false, 0.0f, 0.0f), up).lb, "L1 still held after the D-pad isn't a press");
static_assert(map(grips(true, false, 0.0f, 0.0f), map(grips(false, false, 0.0f, 0.0f), up)).lb, "pressed anew, it is");
static_assert(map(grips(true, false, 0.0f, 1.0f), none).lb && map(grips(true, false, 0.0f, 1.0f), none).ry == -32767,
              "one of them alone: L1 and the stick as usual");
} // namespace check

} // namespace pad

#ifdef _WIN32
} // namespace ovrn
#include "ovrn_gamepad_windows.hpp"
#else

/*!
 * Our udev rules (udev/70-xrhardware.rules) hide the two gamepads Linux makes of the Sense controllers while this file is
 * there, looked at when a controller connects. DriverKit keeps it too; it's gone after a restart of the PC, and SteamVR can
 * start without DriverKit.
 */
constexpr const char *kHideHalvesFlag = "/dev/shm/psvr2-sense-gamepad";

inline bool
hide_half_gamepads(bool hide)
{
	if (!hide) {
		return unlink(kHideHalvesFlag) == 0 || errno == ENOENT;
	}
	const int fd = open(kHideHalvesFlag, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
	if (fd >= 0) {
		close(fd);
	}
	return fd >= 0;
}

/*!
 * Whether programs can still open the gamepad Linux makes of a Sense controller (our udev rules aren't installed, or the
 * controller hasn't reconnected since): Steam then has those, and another one would only be a third.
 */
inline bool
half_gamepads_visible()
{
	bool visible = false;
	DIR *dir = opendir("/sys/class/input");
	for (const dirent *e = dir != nullptr ? readdir(dir) : nullptr; e != nullptr && !visible; e = readdir(dir)) {
		if (strncmp(e->d_name, "event", 5) != 0) {
			continue;
		}
		unsigned id[2] = {};
		const char *names[2] = {"vendor", "product"};
		for (int i = 0; i < 2; i++) {
			const std::string path = std::string("/sys/class/input/") + e->d_name + "/device/id/" + names[i];
			FILE *f = fopen(path.c_str(), "r");
			if (f != nullptr) {
				if (fscanf(f, "%x", &id[i]) != 1) {
					id[i] = 0;
				}
				fclose(f);
			}
		}
		visible = id[0] == 0x054c && (id[1] == 0x0e45 || id[1] == 0x0e46) &&
		          access((std::string("/dev/input/") + e->d_name).c_str(), R_OK) == 0;
	}
	if (dir != nullptr) {
		closedir(dir);
	}
	return visible;
}

//! The gamepad as Linux and Steam see it. RunFrame's thread.
class Gamepad
{
public:
	~Gamepad()
	{
		remove("");
	}

	bool
	present() const
	{
		return m_fd >= 0;
	}

	//! Appears (Steam finds it within a second). Tried again only after a while when it can't.
	void
	add(int64_t now_ns)
	{
		if (m_fd >= 0 || now_ns < m_next_ns) {
			return;
		}
		const int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			failed(now_ns, "open /dev/uinput");
			return;
		}
		bool ok = ioctl(fd, UI_SET_EVBIT, EV_KEY) == 0 && ioctl(fd, UI_SET_EVBIT, EV_ABS) == 0;
		for (int key : {BTN_A, BTN_B, BTN_X, BTN_Y, BTN_TL, BTN_TR, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR}) {
			ok = ok && ioctl(fd, UI_SET_KEYBIT, key) == 0;
		}
		// As the kernel's own Xbox 360 driver has them (drivers/input/joystick/xpad.c).
		for (int code : {ABS_X, ABS_Y, ABS_RX, ABS_RY}) {
			ok = ok && axis(fd, code, -32768, 32767, 16, 128);
		}
		ok = ok && axis(fd, ABS_Z, 0, 255, 0, 0) && axis(fd, ABS_RZ, 0, 255, 0, 0);
		ok = ok && axis(fd, ABS_HAT0X, -1, 1, 0, 0) && axis(fd, ABS_HAT0Y, -1, 1, 0, 0);
		uinput_setup setup = {};
		setup.id.bustype = BUS_USB;
		setup.id.vendor = 0x045e;
		setup.id.product = 0x028e;
		setup.id.version = 0x0114;
		snprintf(setup.name, sizeof(setup.name), "PS VR2 Sense controllers (gamepad)");
		ok = ok && ioctl(fd, UI_DEV_SETUP, &setup) == 0 && ioctl(fd, UI_DEV_CREATE) == 0;
		if (!ok) {
			failed(now_ns, "set it up");
			close(fd);
			return;
		}
		m_fd = fd;
		m_state = {};
		m_taken = false;
		log("ovrn: theater gamepad: the Sense controllers are one gamepad for flat games\n");
	}

	void
	remove(const char *why)
	{
		if (m_fd < 0) {
			return;
		}
		ioctl(m_fd, UI_DEV_DESTROY);
		close(m_fd);
		m_fd = -1;
		if (why[0] != '\0') {
			log("ovrn: theater gamepad: gone (%s)\n", why);
		}
	}

	//! The presses sent since the last call (buttons and the D-pad).
	uint32_t
	pressesTake()
	{
		const uint32_t n = m_presses;
		m_presses = 0;
		return n;
	}

	//! The controllers' state now; @p live false: everything let go (no game on the theater screen).
	void
	update(const pad::Sense &in, bool live)
	{
		if (m_fd < 0) {
			return;
		}
		// What was already held when it takes over (the press that started the game) isn't the game's.
		m_taken = live && (m_taken || pad::idle(in));
		const pad::State now = m_taken ? pad::map(in, m_state) : pad::State{};
		if (now == m_state) {
			return;
		}
		const pad::State &was = m_state;
		key(BTN_A, now.a, was.a);
		key(BTN_B, now.b, was.b);
		key(BTN_X, now.x, was.x);
		key(BTN_Y, now.y, was.y);
		key(BTN_TL, now.lb, was.lb);
		key(BTN_TR, now.rb, was.rb);
		key(BTN_THUMBL, now.ls, was.ls);
		key(BTN_THUMBR, now.rs, was.rs);
		key(BTN_SELECT, now.back, was.back);
		key(BTN_START, now.start, was.start);
		value(ABS_X, now.lx, was.lx);
		value(ABS_Y, now.ly, was.ly);
		value(ABS_RX, now.rx, was.rx);
		value(ABS_RY, now.ry, was.ry);
		value(ABS_Z, now.lt, was.lt);
		value(ABS_RZ, now.rt, was.rt);
		value(ABS_HAT0X, now.hat_x, was.hat_x);
		value(ABS_HAT0Y, now.hat_y, was.hat_y);
		m_presses += (now.hat_x != 0 && was.hat_x == 0) || (now.hat_y != 0 && was.hat_y == 0) ? 1 : 0;
		if (m_count > 0) {
			event(EV_SYN, SYN_REPORT, 0);
			// One write: a whole report, or (its queue is never full for a sink that always takes it) none.
			const ssize_t size = (ssize_t)(m_count * sizeof(m_events[0]));
			if (write(m_fd, m_events, (size_t)size) != size && !m_write_told) {
				m_write_told = true;
				log("ovrn: theater gamepad: a report couldn't be written (%s)\n", strerror(errno));
			}
			m_count = 0;
		}
		m_state = now;
	}

private:
	static bool
	axis(int fd, int code, int min, int max, int fuzz, int flat)
	{
		uinput_abs_setup a = {};
		a.code = (uint16_t)code;
		a.absinfo.minimum = min;
		a.absinfo.maximum = max;
		a.absinfo.fuzz = fuzz;
		a.absinfo.flat = flat;
		return ioctl(fd, UI_SET_ABSBIT, code) == 0 && ioctl(fd, UI_ABS_SETUP, &a) == 0;
	}

	void
	event(int type, int code, int v)
	{
		input_event &e = m_events[m_count++];
		e = {};
		e.type = (uint16_t)type;
		e.code = (uint16_t)code;
		e.value = v;
	}

	void
	key(int code, bool now, bool was)
	{
		if (now != was) {
			m_presses += now ? 1 : 0;
			event(EV_KEY, code, now ? 1 : 0);
		}
	}

	void
	value(int code, int now, int was)
	{
		if (now != was) {
			event(EV_ABS, code, now);
		}
	}

	void
	failed(int64_t now_ns, const char *what)
	{
		if (m_next_ns == 0) {
			log("ovrn: theater gamepad: couldn't %s (%s)\n", what, strerror(errno));
		}
		m_next_ns = now_ns + 10000000000;
	}

	int m_fd = -1;
	int64_t m_next_ns = 0;
	pad::State m_state = {};
	input_event m_events[20]; //!< 10 buttons, 8 axes, the report's end
	size_t m_count = 0;
	bool m_taken = false; //!< the presses go to the game
	bool m_write_told = false;
	uint32_t m_presses = 0;
};

} // namespace ovrn
#endif // _WIN32
