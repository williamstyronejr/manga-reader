// Used by the GLFW backend when there is no usable GPU driver: puts pixels drawn
// by the CPU into the window. One implementation per OS family.
#ifndef PRESENT_H
#define PRESENT_H

#include <stdbool.h>
#include <stdint.h>

#include <GLFW/glfw3.h>

bool present_init(GLFWwindow *window);
// Returns a buffer of at least width x height pixels, or NULL on failure.
uint32_t *present_acquire(int width, int height, int *stride);
// Shows the buffer from the last present_acquire(), which had this size.
void present_commit(int width, int height);
void present_shutdown(void);

#endif
