# SPDX-License-Identifier: CERN-OHL-S-2.0
"""The P4 spacer, built from params.py."""
from build123d import Align, Axis, Cylinder, chamfer

import params as p


def spacer():
    """One post, tape end on the print bed, the screen end's edge chamfered."""
    post = Cylinder(p.POST_D / 2, p.POST_H, align=(Align.CENTER, Align.CENTER, Align.MIN))
    return chamfer(post.edges().group_by(Axis.Z)[-1], length=p.CHAMFER)
