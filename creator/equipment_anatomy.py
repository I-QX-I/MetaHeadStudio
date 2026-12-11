"""Authoring landmarks in Skyrim head-bone space, measured on neutral retail heads."""
import numpy as np
# Height of the half-weight contour and breadth of the transition as functions
# of anterior position. Fitted to the original Spine2/Head skin stream.
NECK_PROFILE = {"male": (-4.4842, -.58487, -.045728, 8.0561, -.053833),
                "female": (-4.2293, -.66708, -.020682, 9.4829, .213305)}


def smooth(value):
    t = np.clip(value, 0., 1.)
    return t*t*(3.-2.*t)


def neck_head_weight(local, tau, gender):
    a,b,c,width,slope = NECK_PROFILE[gender]
    y = local[:,1]
    reference = smooth(.5+(local[:,2]-a-b*y-c*y*y)/np.maximum(3.,width+slope*y))
    # Fade to the actual body's seam weights and the protected jaw at the ends.
    jaw = smooth((tau-.73)/.27)
    return smooth(tau/.23)*((1.-jaw)*reference+jaw)
