/* piv_input.h -- Switch input -> the Android events Unity 4.3 reads.
 *
 * Unity 4.3 receives input through UnityPlayer.nativeInjectEvent(InputEvent)
 * and then reads the event back through JNI (MotionEvent.getX(i), ...). So an
 * event is a Java object of class android/view/MotionEvent or KeyEvent whose
 * payload is one of these structs; jni_android.c serves the getters from it. */
#ifndef PIV_INPUT_H
#define PIV_INPUT_H
#include <stdint.h>

#define PIV_MAX_POINTERS 10

/* Unity 4.3 enumerates the Android input devices the Java side reports. The
 * port reports one gamepad so that Input.GetJoystickNames() is not empty; the
 * actual controls arrive as MotionEvents (controller taps), so this profile
 * is only what getMotionRanges() and getName() describe. */
#define PIV_PAD_DEVICE_ID 7
#define PIV_PAD_NAME "NVIDIA Corporation NVIDIA Controller v01.04"
#define PIV_PAD_SOURCES 0x01000511 /* JOYSTICK | GAMEPAD | DPAD | KEYBOARD */
#define PIV_SRC_JOYSTICK 0x01000010
#define PIV_SRC_GAMEPAD_KEYS 0x00000501 /* GAMEPAD | KEYBOARD, as a pad's KeyEvent */
#define PIV_AXES 24                   /* MotionEvent.AXIS_X (0) .. AXIS_BRAKE (23) */

typedef struct {
  int32_t action;          /* MotionEvent action incl. pointer index bits */
  int32_t count;
  int32_t id[PIV_MAX_POINTERS];
  float x[PIV_MAX_POINTERS], y[PIV_MAX_POINTERS];
  int64_t down_time_ms, event_time_ms;
  int32_t source;          /* 0x1002 touchscreen */
  int32_t device_id;
  float axis[PIV_AXES];    /* joystick events: getAxisValue(AXIS_*) */
} PivMotion;

typedef struct {
  int32_t action;          /* ACTION_DOWN 0 / ACTION_UP 1 */
  int32_t key_code;
  int32_t meta_state;
  int32_t repeat;
  int32_t unicode;
  int32_t source;          /* 0x501 gamepad | 0x101 keyboard */
  int32_t device_id;
  int64_t down_time_ms, event_time_ms;
} PivKey;

/* The gamepad's axes, as InputDevice.getMotionRanges() lists them. */
extern const int piv_pad_axes[];
extern const int piv_pad_naxes;

void piv_input_init(void);
void piv_input_frame(void);   /* poll the pads/touch and inject events (main loop) */

/* The size the engine renders at: the largest full-window GL viewport seen
 * (piv_compat.c's glViewport wrapper), else the window. Touch events are in
 * this space -- Unity maps MotionEvent coordinates through its own screen
 * size, which is not always the window (hardware 2026-11-23: a 128x128
 * engine viewport in a 1280x720 window). */
void piv_engine_size(int *w, int *h);

#endif
