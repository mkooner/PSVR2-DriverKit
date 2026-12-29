# Sense controller 3D models — attribution and licence

The files in `playstation_vr2_sense_left/` and `playstation_vr2_sense_right/` are the PlayStation
VR2 Sense controller render models from the **MetalVR** project
(<https://github.com/metalsharp/MetalVR>, reference copy at commit `2867a47`,
`steamvr/metalvr/resources/rendermodels/metalvr_sense_left|right/`), in the SteamVR render-model
format that `hv_model_file.hpp` reads (a folder with OBJ parts, MTL and JSON).

MetalVR is licensed under the MIT licence, reproduced below. Copyright (c) 2026 The MetalVR authors.

## Changes made here

- The folders are named `playstation_vr2_sense_left` / `playstation_vr2_sense_right` because that
  is the name `modelFolders()` in `hv_model_file.hpp` looks for; the main JSON inside each is
  renamed to match the folder (the loader keys the JSON's name off the folder's name). Its content
  is an unmodified copy of MetalVR's `metalvr_sense_left.json` / `metalvr_sense_right.json`.
- Each folder's combined `.obj` (`metalvr_sense_left.obj` / `metalvr_sense_right.obj`) and the
  original-named JSON copy were removed: the loader reads only the part files the JSON names, and
  the combined models are not referenced there. Everything else is an unmodified copy.
- The part, MTL and PNG file names are unchanged, so the OBJ → MTL (`mtllib`) → PNG (`map_Kd`)
  chain resolves inside each folder as MetalVR shipped it.

## The MIT licence (MetalVR's, for these files)

MIT License

Copyright (c) 2026 The MetalVR authors

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
associated documentation files (the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge, publish, distribute,
sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.