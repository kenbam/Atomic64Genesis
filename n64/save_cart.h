#ifndef SAVE_CART_H
#define SAVE_CART_H
void save_load(void);           /* from the cartridge's save memory */
void save_frame(void);          /* once a frame: writes what the game changed, some time after its last change */
#endif
