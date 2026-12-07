#pragma once
// The published stable manifest, byte for byte: release v5.2.0 of ristllin/nimbus-fw-releases (asset manifest.json,
// 1,555 B, sha256 8289d0ea3a9ee5776be4793a647bdeae31ad003fa5c5251884bd9940671860a5, read on 7 Dec 2026 by lane E2-Z65
// with `gh release download v5.2.0 -p manifest.json`). Recorded external data: never edit by hand.
static const char kPublishedV520Manifest[] = R"MANIFEST({
 "schema": 2,
 "version": "v5.2.0",
 "build": "v5.2.0",
 "notes": "Plain-file logs, no built-in food help; routines no longer write, send or use your connectors",
 "variants": {
  "nimbus-tft": {
   "url": "https://github.com/ristllin/nimbus-fw-releases/releases/download/v5.2.0/firmware-nimbus-tft.bin",
   "size": 6300176,
   "sha256": "c0099efd576e80a0a6546c980c0923b648a0921c2b27a2dc3cce64687e66bb76",
   "sig": "MEYCIQDgd8udKuFLlVaPu+vjBvpnoRlcYfTIcEiXWqSviIv5nQIhAIiwBtsUQ982tm7MiFJhsmNKVwskrDm7ZrdQenbegE9Q"
  },
  "freenove-28": {
   "url": "https://github.com/ristllin/nimbus-fw-releases/releases/download/v5.2.0/firmware-freenove.bin",
   "size": 6335136,
   "sha256": "8482aeb2865b9dde191306e0a0e5e3c92d7c0b869c66e4862dd58a8287fd7e8b",
   "sig": "MEUCIQD/MIk/sO0wXgT0wR2W0FM3fYBxYwvPsP0X7QVteaabegIgIN7ZskJK5KcOD4/zr1CSVpmVGc6i1ZP+8jwHhTbvFFA="
  },
  "freenove-35": {
   "url": "https://github.com/ristllin/nimbus-fw-releases/releases/download/v5.2.0/firmware-freenove-35.bin",
   "size": 6335216,
   "sha256": "9c0bfe4bd060ebc1def558786f9149416d97916deb50f6328e3776dad0941c4a",
   "sig": "MEQCIDEezyLOwAAx41ASMS3JxRl3mvRIP1KaCXcspKVeWIx1AiB3oD7BAZvi8v/z1E2P48sa07tmUr9Cn07c8c5fP7vGfg=="
  },
  "freenove-40": {
   "url": "https://github.com/ristllin/nimbus-fw-releases/releases/download/v5.2.0/firmware-freenove-40.bin",
   "size": 6335200,
   "sha256": "d9a6e87e68cd66dadd50ab533318a85e1087ae01b6b108d11dd106d7632e3b5c",
   "sig": "MEQCIH0io6R/x+SrZWQnFfglDcfbZEV9NtJV8UH9K3FPJHC2AiBnyCyz/6TboX7HMfJ/Uu7XT3hbCW1ySguh6hSamHIsyA=="
  }
 }
}
)MANIFEST";
