// SwitchRecomp: FXAA 3.11 quality on the display-encoded values of img (hdr_out.frag, fsr1_fxaa.frag)
float L(vec2 p) { return dot(texture(img, p).rgb, vec3(0.299, 0.587, 0.114)); }
vec3 fxaa(vec2 uv) {
    vec2 rc = 1.0 / vec2(textureSize(img, 0));
    vec3 rgbM = texture(img, uv).rgb;
    float M = dot(rgbM, vec3(0.299, 0.587, 0.114));
    float N = L(uv + vec2(0, -rc.y)), S = L(uv + vec2(0, rc.y)), E = L(uv + vec2(rc.x, 0)), W = L(uv + vec2(-rc.x, 0));
    float mx = max(max(N, W), max(E, max(S, M))), mn = min(min(N, W), min(E, min(S, M))), range = mx - mn;
    if (range < max(0.0312, mx * 0.125)) return rgbM;
    float NW = L(uv + vec2(-rc.x, -rc.y)), NE = L(uv + vec2(rc.x, -rc.y)), SW = L(uv + vec2(-rc.x, rc.y)),
          SE = L(uv + vec2(rc.x, rc.y));
    float NS = N + S, WE = W + E, subNSWE = NS + WE, eH1 = -2.0 * M + NS, eV1 = -2.0 * M + WE, NESE = NE + SE,
          NWNE = NW + NE, eH2 = -2.0 * E + NESE, eV2 = -2.0 * N + NWNE;
    float NWSW = NW + SW, SWSE = SW + SE, eH4 = abs(eH1) * 2.0 + abs(eH2), eV4 = abs(eV1) * 2.0 + abs(eV2),
          eH3 = -2.0 * W + NWSW, eV3 = -2.0 * S + SWSE;
    float eH = abs(eH3) + eH4, eV = abs(eV3) + eV4;
    bool horz = eH >= eV;
    float len = horz ? rc.y : rc.x;
    float subA = subNSWE * 2.0 + NWSW + NESE;
    if (!horz) { N = W; S = E; }
    float subB = subA * (1.0 / 12.0) - M;
    float gN = N - M, gS = S - M, lNN = N + M, lSS = S + M;
    bool pairN = abs(gN) >= abs(gS);
    float grad = max(abs(gN), abs(gS));
    if (pairN) len = -len;
    float subC = clamp(abs(subB) / range, 0.0, 1.0);
    vec2 posB = uv;
    vec2 off = horz ? vec2(rc.x, 0.0) : vec2(0.0, rc.y);
    if (!horz) posB.x += len * 0.5; else posB.y += len * 0.5;
    vec2 pN = posB - off, pP = posB + off;
    float subD = -2.0 * subC + 3.0, subE = subC * subC;
    if (!pairN) lNN = lSS;
    float gsc = grad * 0.25, MM = M - lNN * 0.5, subF = subD * subE;
    bool mLT0 = MM < 0.0;
    float eN = L(pN) - lNN * 0.5, eP = L(pP) - lNN * 0.5;
    bool dN = abs(eN) >= gsc, dP = abs(eP) >= gsc;
    const float st[11] = float[](1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0, 8.0, 8.0, 8.0, 8.0);
    for (int i = 0; i < 11 && !(dN && dP); i++) {
        if (!dN) { pN -= off * st[i]; eN = L(pN) - lNN * 0.5; dN = abs(eN) >= gsc; }
        if (!dP) { pP += off * st[i]; eP = L(pP) - lNN * 0.5; dP = abs(eP) >= gsc; }
    }
    float dstN = horz ? uv.x - pN.x : uv.y - pN.y, dstP = horz ? pP.x - uv.x : pP.y - uv.y;
    bool goodN = (eN < 0.0) != mLT0, goodP = (eP < 0.0) != mLT0;
    float spanLen = dstP + dstN;
    bool dirN = dstN < dstP;
    float dst = min(dstN, dstP);
    bool good = dirN ? goodN : goodP;
    float subG = subF * subF, pxOff = dst * (-1.0 / spanLen) + 0.5, subH = subG * 0.75;
    float o2 = max(good ? pxOff : 0.0, subH);
    vec2 p = uv;
    if (!horz) p.x += o2 * len; else p.y += o2 * len;
    return texture(img, p).rgb;
}
