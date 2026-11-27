#import <UIKit/UIKit.h>

@interface KeyboardInput : NSObject

+ (void)initKeycodeTable;
+ (BOOL)sendKeyEvent:(UIKey *)key down:(BOOL)isDown;
// sendKeyEvents=NO skips the key down/up event: on MC 26.3+ (SDL3) SDL already
// sends every hardware key itself (GCKeyboard), so the game would see it twice.
+ (BOOL)sendKeyEvent:(UIKey *)key down:(BOOL)isDown keyEvents:(BOOL)sendKeyEvents;
// sendChars=NO skips the typed characters: a focused text field (SDL's own after
// SDL_StartTextInput, or the launcher's TrackedTextField) already turns the same key
// press into text. SurfaceViewController.pressesBegan decides both ([KB-GATE]).
+ (BOOL)sendKeyEvent:(UIKey *)key down:(BOOL)isDown keyEvents:(BOOL)sendKeyEvents chars:(BOOL)sendChars;

@end
