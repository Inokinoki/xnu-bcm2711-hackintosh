/*
 * gnustep-gui's XIB and storyboard loaders message NSXMLElement, which gnustep-base built without libxml2 does not
 * have. With the gnustep-1.9 ABI that only leaves the link-time class reference unresolved: classes are found by
 * name at run time, so [NSXMLElement class] is Nil and those loaders do nothing. This defines the reference.
 * Compiled into libgnustep-gui by userland/x11/build-gnustep.sh.
 */
const char __objc_class_name_NSXMLElement = 0;
