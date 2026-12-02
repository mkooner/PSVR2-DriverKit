// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  What monado-service and psvr2-recolor share: small grey pictures one way, the room's colours the other.
 * @ingroup comp_main
 */
#pragma once

#include <stdint.h>

#define RECOLOR_MAGIC 0x52434c36u
#define RECOLOR_SIZE 256 //!< Pixels of one eye's small picture.
#define RECOLOR_ROOM_W 768 //!< The room all around, a full equirectangular picture.
#define RECOLOR_ROOM_H 384
#define RECOLOR_SHM_FD 3 //!< In the program: the memory, and the event that a picture is there.
#define RECOLOR_EVENT_FD 4

struct recolor_map
{
	float ms;      //!< What the last round took, the model included.
	float learned; //!< Of what's in view, 0 to 1.
	float unknown; //!< Of what's in view, 0 to 1: new, the model is quick for it. The rest that isn't learned can wait.
	//! The whole room's brightness curve (perceptual), locked too. amount 0: the camera's own.
	float black, white, gamma, amount;
	/*!
	 * The model's newest guess, toned as the room's colours: every pixel of both small pictures, so that the whole
	 * picture has colour, also what isn't learned yet and what's in front of the room. live_ok 0: none yet.
	 */
	float live_ok;
	float live_q[2][4]; //!< The cameras' orientation for the guess.
	float live[2][2][RECOLOR_SIZE * RECOLOR_SIZE]; //!< Eye, a or b, pixel.
	//! Colour a and b (0: not known yet), and the darkest and brightest seen there (perceptual).
	float room[RECOLOR_ROOM_H][RECOLOR_ROOM_W][4];
};

struct recolor_shm
{
	uint32_t magic;
	uint32_t busy;  //!< Atomic. 1: the picture is the program's. The service writes it only at 0.
	uint32_t count; //!< Atomic. Maps published so far; map[count & 1] is the newest.
	uint32_t ready; //!< Atomic. The model is loaded.
	uint32_t reset; //!< Atomic. Changes: forget the room.
	uint32_t runs;  //!< Atomic. How often the model ran.
	float q[2][4];  //!< The cameras' orientation in the room.
	float y[2][RECOLOR_SIZE * RECOLOR_SIZE]; //!< Linear light, 0 to 1.
	struct recolor_map map[2];
};
