# Meta's models: the build tools

`tools/` turns Meta's Quest 3 hand tracking models, from firmware **you** provide, into the ONNX files the tracker's
Meta mode runs. Nothing of Meta's is in this repo, and what the tools write holds Meta's weights: keep it private.
The release installer runs them for you (`install.bat`, "Meta's models"); `tools/README.md` has the steps by hand.
