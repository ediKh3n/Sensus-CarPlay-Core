/* page.h - which page the next iPhone is for. The car's own CarPlay page cannot show the large picture, an iPhone keeps the size it was told as it connected, and this app may go on running behind that page.
 *
 *   PAGE_OURS     this app was the last one to show CarPlay, or nothing else is known: the next iPhone gets the large size
 *   PAGE_THEIRS   the car's own page has been opened since: the next one gets the car's size. data\theirs keeps that for the app's next start
 *
 * An iPhone that is plugged in while this app is closed is no reason for the car's size. In an XC40 with a 3.2 (0.8.2, run 66) the car's own page did not come up then, and this app was opened 8 seconds later: its picture
 * would have been small until the iPhone was unplugged once more. Where the car's own page does come up, the menu says so.
 *
 * OURS -> THEIRS, and back as soon as this app is in full view or opened, or the page asks for the large size. */
#pragma once
#include "internal.h"

void page_remembered(void);                            /* the app starts, and may have wished for the large size: not in PAGE_THEIRS */
void page_gone(u32 elapsed);                           /* discard a pending size change when DiPO.exe ends */
void page_look(int place);                             /* at each look, before size_keep(), which does what is wished for here. place: PLACE_... of this app */
