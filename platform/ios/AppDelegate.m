#import "AppDelegate.h"
#import "GameViewController.h"

@implementation AppDelegate
@synthesize window = _window;

- (BOOL)application:(UIApplication *)application
    didFinishLaunchingWithOptions:(NSDictionary *)launchOptions
{
    GameViewController *vc;
    (void)application;
    (void)launchOptions;
    _window = [[UIWindow alloc] initWithFrame:[[UIScreen mainScreen] bounds]];
    vc = [[GameViewController alloc] init];
    [_window setRootViewController:vc];
    [vc release];
    [_window makeKeyAndVisible];
    return YES;
}

- (void)dealloc
{
    [_window release];
    [super dealloc];
}
@end
