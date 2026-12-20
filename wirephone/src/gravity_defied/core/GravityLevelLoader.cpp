#include "GravityLevelLoader.h"

#include "GravityPhysics.h"
#include "GravityRenderer.h"

#include <algorithm>
#include <climits>

int GravityLevelLoader::field_133 = 0;
int GravityLevelLoader::field_134 = 0;
int GravityLevelLoader::field_135 = 0;
int GravityLevelLoader::field_136 = 0;

const int GravityLevelLoader::field_114 = 0;
const int GravityLevelLoader::field_115 = 1;
const int GravityLevelLoader::field_116 = 2;
const int GravityLevelLoader::field_117 = 0;
const int GravityLevelLoader::field_118 = 1;
bool GravityLevelLoader::isEnabledPerspective = true;
bool GravityLevelLoader::isEnabledShadows = true;

GravityLevelLoader::GravityLevelLoader(const uint8_t* data, size_t size)
  : levelOffsetInFile(3), field_132(0), levelReader(data, size),
    valid(false), gameLevel(NULL), field_125(0), field_126(-1),
    levelNames(3), field_129(0), field_130(0), field_131(0),
    field_137(0), field_138(0)
{
    for (int i = 0; i < 3; ++i) {
        field_123[i] = (int)((int64_t)((GravityPhysics::const175_1_half[i] + 19660) >> 1) * (int64_t)((GravityPhysics::const175_1_half[i] + 19660) >> 1) >> 16);
        field_124[i] = (int)((int64_t)((GravityPhysics::const175_1_half[i] - 19660) >> 1) * (int64_t)((GravityPhysics::const175_1_half[i] - 19660) >> 1) >> 16);
    }

    valid = loadLevels();
    if (valid) {
        method_87();
    }
}

GravityLevelLoader::~GravityLevelLoader()
{
    delete gameLevel;
}

bool GravityLevelLoader::isReady() const
{
    return valid && gameLevel != NULL && gameLevel->pointsCount >= 2;
}

bool GravityLevelLoader::loadLevels()
{
    for (int league = 0; league < 3; ++league) {
        int levelCount;
        if (!levelReader.readI32(levelCount) || levelCount < 1 || levelCount > 64) {
            return false;
        }
        levelOffsetInFile[league].resize(levelCount);
        levelNames[league].resize(levelCount);

        for (int levelNo = 0; levelNo < levelCount; ++levelNo) {
            int offset;
            if (!levelReader.readI32(offset) || offset < 0 ||
                static_cast<size_t>(offset) >= levelReader.length()) {
                return false;
            }
            levelOffsetInFile[league][levelNo] = offset;

            char name[41];
            int nameLength = 0;
            bool terminated = false;
            for (; nameLength < 40; ++nameLength) {
                uint8_t value;
                if (!levelReader.readU8(value)) {
                    return false;
                }
                if (value == 0) {
                    terminated = true;
                    break;
                }
                name[nameLength] = value == '_' ? ' ' : static_cast<char>(value);
            }
            if (!terminated) {
                return false;
            }
            name[nameLength] = '\0';
            levelNames[league][levelNo] = name;
        }
    }
    return levelReader.good();
}

std::string GravityLevelLoader::getName(int league, int level)
{
    if (league < 0 || league >= static_cast<int>(levelNames.size()) ||
        level < 0 || level >= static_cast<int>(levelNames[league].size())) {
        return "---";
    }
    return levelNames[league][level];
}

void GravityLevelLoader::method_87()
{
    method_88(field_125, field_126 + 1);
}

int GravityLevelLoader::method_88(int league, int level)
{
    if (league < 0 || league >= static_cast<int>(levelNames.size()) ||
        levelNames[league].empty()) {
        valid = false;
        return -1;
    }
    field_125 = league;
    field_126 = level;
    if (field_126 < 0 || field_126 >= static_cast<int>(levelNames[field_125].size())) {
        field_126 = 0;
    }

    method_89(field_125 + 1, field_126 + 1);
    return field_126;
}

void GravityLevelLoader::method_89(int league, int level)
{
    int leagueIndex = league - 1;
    int levelIndex = level - 1;
    if (leagueIndex < 0 || leagueIndex >= static_cast<int>(levelOffsetInFile.size()) ||
        levelIndex < 0 ||
        levelIndex >= static_cast<int>(levelOffsetInFile[leagueIndex].size()) ||
        !levelReader.setPos(levelOffsetInFile[leagueIndex][levelIndex])) {
        valid = false;
        return;
    }
    if (gameLevel == NULL) {
        gameLevel = new GravityLevel();
    }
    if (gameLevel == NULL || !gameLevel->load(levelReader)) {
        valid = false;
        return;
    }
    method_96(gameLevel);
}

void GravityLevelLoader::method_90(int var1)
{
    (void)var1;
    field_129 = gameLevel->startPosX << 1;
    field_130 = gameLevel->startPosY << 1;
}

int GravityLevelLoader::method_91()
{
    return gameLevel->pointPositions[gameLevel->finishFlagPoint][0] << 1;
}

int GravityLevelLoader::method_92()
{
    return gameLevel->pointPositions[gameLevel->startFlagPoint][0] << 1;
}

int GravityLevelLoader::method_93()
{
    return gameLevel->startPosX << 1;
}

int GravityLevelLoader::method_94()
{
    return gameLevel->startPosY << 1;
}

int GravityLevelLoader::method_95(int var1)
{
    return gameLevel->method_181(var1 >> 1);
}

void GravityLevelLoader::method_96(GravityLevel* gameLevel)
{
    field_131 = INT_MIN;
    this->gameLevel = gameLevel;
    int var2 = gameLevel->pointsCount;
    if (field_121.empty() || field_132 < var2) {
        field_132 = var2 < 100 ? 100 : var2;
        field_121.assign(field_132, std::vector<int>(2));
    }

    field_133 = 0;
    field_134 = 0;
    field_135 = gameLevel->pointPositions[field_133][0];
    field_136 = gameLevel->pointPositions[field_134][0];

    for (int var3 = 0; var3 < var2; ++var3) {
        int var4 = gameLevel->pointPositions[(var3 + 1) % var2][0] - gameLevel->pointPositions[var3][0];
        int var5 = gameLevel->pointPositions[(var3 + 1) % var2][1] - gameLevel->pointPositions[var3][1];
        if (var3 != 0 && var3 != var2 - 1) {
            field_131 = field_131 < gameLevel->pointPositions[var3][0] ? gameLevel->pointPositions[var3][0] : field_131;
        }

        int var6 = -var5;
        int var8 = GravityPhysics::getSmthLikeMaxAbs(var6, var4);
        field_121[var3][0] = (int)(((int64_t)var6 << 32) / (int64_t)var8 >> 16);
        field_121[var3][1] = (int)(((int64_t)var4 << 32) / (int64_t)var8 >> 16);
        if (gameLevel->startFlagPoint == 0 && gameLevel->pointPositions[var3][0] > gameLevel->startPosX) {
            gameLevel->startFlagPoint = var3 + 1;
        }

        if (gameLevel->finishFlagPoint == 0 && gameLevel->pointPositions[var3][0] > gameLevel->finishPosX) {
            gameLevel->finishFlagPoint = var3;
        }
    }

    field_133 = 0;
    field_134 = 0;
    field_135 = 0;
    field_136 = 0;
}

void GravityLevelLoader::setMinMaxX(int minX, int maxX)
{
    gameLevel->setMinMaxX(minX, maxX);
}

void GravityLevelLoader::renderLevel3D(GravityRenderer* gameCanvas, int xF16, int yF16)
{
    if (gameCanvas != nullptr) {
        gameCanvas->setColor(0, 170, 0);
        xF16 >>= 1;
        yF16 >>= 1;
        gameLevel->renderLevel3D(gameCanvas, xF16, yF16);
    }
}

void GravityLevelLoader::renderTrackNearestLine(GravityRenderer* canvas)
{
    canvas->setColor(0, 255, 0);
    gameLevel->renderTrackNearestGreenLine(canvas);
}

void GravityLevelLoader::method_100(int var1, int var2, int var3)
{
    gameLevel->method_184((var1 + 98304) >> 1, (var2 - 98304) >> 1, var3 >> 1);
    var2 >>= 1;
    var1 >>= 1;
    field_134 = field_134 < gameLevel->pointsCount - 1 ? field_134 : gameLevel->pointsCount - 1;
    field_133 = field_133 < 0 ? 0 : field_133;
    if (var2 > field_136) {
        while (field_134 < gameLevel->pointsCount - 1 && var2 > gameLevel->pointPositions[++field_134][0]) {
        }
    } else if (var1 < field_135) {
        while (field_133 > 0 && var1 < gameLevel->pointPositions[--field_133][0]) {
        }
    } else {
        while (field_133 < gameLevel->pointsCount && var1 > gameLevel->pointPositions[++field_133][0]) {
        }

        if (field_133 > 0) {
            --field_133;
        }

        while (field_134 > 0 && var2 < gameLevel->pointPositions[--field_134][0]) {
        }

        field_134 = field_134 + 1 < gameLevel->pointsCount - 1 ? field_134 + 1 : gameLevel->pointsCount - 1;
    }

    field_135 = gameLevel->pointPositions[field_133][0];
    field_136 = gameLevel->pointPositions[field_134][0];
}

int GravityLevelLoader::method_101(GravityMotoState* var1, int var2)
{
    int var16 = 0;
    int8_t var17 = 2;
    int var18 = var1->xF16 >> 1;
    int var19 = var1->yF16 >> 1;
    if (isEnabledPerspective) {
        var19 -= 65536;
    }

    int var20 = 0, var21 = 0;

    for (int var22 = field_133; var22 < field_134; ++var22) {
        int var4 = gameLevel->pointPositions[var22][0];
        int var5 = gameLevel->pointPositions[var22][1];
        int var6 = gameLevel->pointPositions[var22 + 1][0];
        int var7;
        if ((var7 = gameLevel->pointPositions[var22 + 1][1]) < var5) {
            ;
        }

        if (var18 - field_123[var2] <= var6 && var18 + field_123[var2] >= var4) {
            int var8 = var4 - var6;
            int var9 = var5 - var7;
            int var10 = (int)((int64_t)var8 * (int64_t)var8 >> 16) + (int)((int64_t)var9 * (int64_t)var9 >> 16);
            int var11 = (int)((int64_t)(var18 - var4) * (int64_t)(-var8) >> 16) + (int)((int64_t)(var19 - var5) * (int64_t)(-var9) >> 16);
            int var12;
            if ((var10 < 0 ? -var10 : var10) >= 3) {
                var12 = (int)(((int64_t)var11 << 32) / (int64_t)var10 >> 16);
            } else {
                var12 = (var11 > 0 ? 1 : -1) * (var10 > 0 ? 1 : -1) * INT_MAX;
            }

            if (var12 < 0) {
                var12 = 0;
            }

            if (var12 > 65536) {
                var12 = 65536;
            }

            int var13 = var4 + (int)((int64_t)var12 * (int64_t)(-var8) >> 16);
            int var14 = var5 + (int)((int64_t)var12 * (int64_t)(-var9) >> 16);
            var8 = var18 - var13;
            var9 = var19 - var14;
            int8_t var3;
            int64_t var23;
            if ((var23 = ((int64_t)var8 * (int64_t)var8 >> 16) + ((int64_t)var9 * (int64_t)var9 >> 16)) < (int64_t)field_123[var2]) {
                if (var23 >= (int64_t)field_124[var2]) {
                    var3 = 1;
                } else {
                    var3 = 0;
                }
            } else {
                var3 = 2;
            }

            if (var3 == 0 && (int)((int64_t)field_121[var22][0] * (int64_t)var1->field_382 >> 16) + (int)((int64_t)field_121[var22][1] * (int64_t)var1->field_383 >> 16) < 0) {
                field_137 = field_121[var22][0];
                field_138 = field_121[var22][1];
                return 0;
            }

            if (var3 == 1 && (int)((int64_t)field_121[var22][0] * (int64_t)var1->field_382 >> 16) + (int)((int64_t)field_121[var22][1] * (int64_t)var1->field_383 >> 16) < 0) {
                ++var16;
                var17 = 1;
                if (var16 == 1) {
                    var20 = field_121[var22][0];
                    var21 = field_121[var22][1];
                } else {
                    var20 += field_121[var22][0];
                    var21 += field_121[var22][1];
                }
            }
        }
    }

    if (var17 == 1) {
        if ((int)((int64_t)var20 * (int64_t)var1->field_382 >> 16) + (int)((int64_t)var21 * (int64_t)var1->field_383 >> 16) >= 0) {
            return 2;
        }

        field_137 = var20;
        field_138 = var21;
    }

    return var17;
}
