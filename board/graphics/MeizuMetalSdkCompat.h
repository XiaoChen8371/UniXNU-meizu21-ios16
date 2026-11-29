/* SPDX-License-Identifier: MIT
 * Declaration provided by newer SDKs. The native shared-event frontend
 * implements this selector; the iOS 16.5 SDK omits its declaration.
 */
#import <Foundation/Foundation.h>
@interface NSObject (MeizuNativeSharedEventDeclaration)
- (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)timeout;
@end
