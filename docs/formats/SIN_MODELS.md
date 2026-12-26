# Attachment points and size of SiN models

From the code of `sin.exe` (disassembled) and the files of SiN Gold. The geometry is in SBM (triangles) and SAM (positions)
files; the definition (`.def`) puts them together.

- `scale S` and `origin X Y Z`: the model in the game is (position + origin) * scale. The exported models have this size.
- `id N group NAME ... bone BONE PITCH YAW ROLL`: the group with the number N - 1 in the SBM is a single triangle, that marks
  a place for another model. The angles are optional.

The place of another model, in each pose, for the corners a, b, c of the triangle:

1. Its origin is the centre of the triangle.
2. e = b - a, n = e x (c - a), both of length 1. The rows n, e x n, -e are the axes of the triangle.
3. The axes (forward, left, up) of the three angles are multiplied by them.
4. The result is a mirror image. The game turns it into angles and back: the forward direction stays, and so do the heights
   of the left and up directions. That gives a rotation, in which weapons are upright.

The other model has its own scale and origin, and is not scaled by the definition of the model that carries it. The game does
step 4 in the axes of the world, the export in those of the model: they differ only for a character that is not upright.
A tag with the bit 0x800 of the triangle number uses another formula, that the demos never use; it is not exported.

## In the glTF files

Each `bone` is an empty node with its name (`gun`, `barrel`, `hat`...) and the same animation as the model. To put a weapon in
a hand in Blender, import both and make the weapon a child of the `gun` object without keeping its transform (parent, then
clear the parent inverse). Use the models that the characters carry (`asrifle_w`, `shotgun_w`...), not the first person ones.

Checked in Blender 4.2 with a shotgun on `pl_blade` and an assault rifle on `grunt`: they point forward, are upright and touch
the hand (closest points about 1 unit apart).
