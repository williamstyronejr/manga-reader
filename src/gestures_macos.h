// Fingers on the touchpad of a Mac, which GLFW does not tell about.
#ifndef GESTURES_MACOS_H
#define GESTURES_MACOS_H

#include <GLFW/glfw3.h>

// Calls this whenever two fingers have moved apart or together, with the factor since the
// last time, during glfwPollEvents and the like. There can be one window only.
void gestures_listen(GLFWwindow *window, void (*zoomed)(float factor));

#endif
