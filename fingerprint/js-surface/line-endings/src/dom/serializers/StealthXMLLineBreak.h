/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_dom_StealthXMLLineBreak_h
#define mozilla_dom_StealthXMLLineBreak_h

// The default line break of the XML and HTML serializers is Windows' on every
// build: a page reads it from the text/html of a dragstart, a copy or a paste,
// "\r\n" on a Windows Firefox and "\n" on Linux.
//
// nsXMLContentSerializer::Init passes this literal to AssignLiteral on its
// platform/default branch, where Mozilla's text has NS_LINEBREAK ("\015\012"
// on Windows: the same literal). The branches of the flags that ask for CR, LF
// or CRLF are untouched.
#define STEALTH_NATIVE_LINEBREAK "\r\n"

#endif  // mozilla_dom_StealthXMLLineBreak_h
