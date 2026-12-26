/*
 * macmenu.m - the game's entries in the Mac's menu bar.
 *
 * On Windows F10 opens the host's menu over the picture. On a Mac that key may
 * never arrive: macOS keeps it for "Application windows" when it is set so in
 * its keyboard settings, as F11 is by itself for "Show Desktop". So the same
 * entries are in the menu bar too, under "Game", and the entry every Mac
 * application has for its settings, with Cmd and the comma, opens the menu
 * over the picture.
 */
#import <Cocoa/Cocoa.h>
#include "posix.h"

static const hle_menu_item_t *(*g_items)(int *n);
static void (*g_chosen)(int id);

@interface TLJMenu : NSObject <NSMenuDelegate>
@end
@implementation TLJMenu
- (void)choose:(NSMenuItem *)item { g_chosen((int)item.tag); }
- (void)fill:(NSMenu *)menu with:(const hle_menu_item_t *)items count:(int)n {
    menu.autoenablesItems = NO;
    [menu removeAllItems];
    for (int i = 0; i < n; i++) {
        if (!items[i].label) { [menu addItem:NSMenuItem.separatorItem]; continue; }
        NSMenuItem *m = [menu addItemWithTitle:@(items[i].label) action:@selector(choose:) keyEquivalent:@""];
        m.target = self;
        m.tag = items[i].id;
        m.state = items[i].checked ? NSControlStateValueOn : NSControlStateValueOff;
        m.enabled = items[i].sub || items[i].id;
        if (!items[i].sub) continue;
        m.submenu = [[NSMenu alloc] initWithTitle:m.title];
        [self fill:m.submenu with:items[i].sub count:items[i].nsub];
    }
}
- (void)menuNeedsUpdate:(NSMenu *)menu {             /* before it opens: the check marks as they are now */
    int n;
    const hle_menu_item_t *items = g_items(&n);
    [self fill:menu with:items count:n];
}
- (void)opened:(NSNotification *)note { (void)note; mac_away(1); }
- (void)closed:(NSNotification *)note { (void)note; mac_away(0); }
@end

/* `items` gives the entries, `chosen` hears which one it was, while AppKit is
 * still at it: the host does it later. `settings` is the id of the
 * application menu's own entry, which SDL makes and leaves gray. */
void mac_menu(const hle_menu_item_t *(*items)(int *n), void (*chosen)(int id), int settings) {
    static TLJMenu *it;
    NSMenu *bar = NSApp.mainMenu;
    if (it || !bar.numberOfItems) return;
    it = [TLJMenu new];
    g_items = items, g_chosen = chosen;
    NSMenuItem *game = [[NSMenuItem alloc] initWithTitle:@"Game" action:nil keyEquivalent:@""];
    game.submenu = [[NSMenu alloc] initWithTitle:@"Game"];
    game.submenu.delegate = it;
    [bar insertItem:game atIndex:1];
    for (NSMenuItem *m in [bar itemAtIndex:0].submenu.itemArray)
        if ([m.keyEquivalent isEqual:@","]) m.title = @"Settings…", m.target = it, m.action = @selector(choose:), m.tag = settings;
    [NSNotificationCenter.defaultCenter addObserver:it selector:@selector(opened:) name:NSMenuDidBeginTrackingNotification object:nil];
    [NSNotificationCenter.defaultCenter addObserver:it selector:@selector(closed:) name:NSMenuDidEndTrackingNotification object:nil];
}
