/* Back to the menu without the RESET button. Only on a SummerCart64 */
#ifndef TO_MENU_H
#define TO_MENU_H
#include <stdbool.h>
bool to_menu_can(void);
/* Only comes back if the cartridge didn't answer or is still writing a save to the card. After sound_rest(), and with the battery save written */
void to_menu(void);
#endif
