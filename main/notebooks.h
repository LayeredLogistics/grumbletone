#pragma once

#include <string>
#include <vector>

struct TopicInfo {
    std::string name;
    std::string summary;
    bool pending_forget = false;
};

struct CharacterCard {
    std::string name;
    std::string personality;
    std::string voice;
    std::string face;  // "radio" for Grumbletone, otherwise a short recipe id
    uint8_t hue = 0;
};

void NotebooksInit();
void NotebooksPurgeExpired();

std::string NotebookSave(const std::string& topic, const std::string& text);
std::string NotebookLogReading(const std::string& topic, const std::string& label,
                               const std::string& value, const std::string& unit);
std::string NotebookRecallReading(const std::string& topic, const std::string& label);
std::string NotebookCompareReading(const std::string& topic, const std::string& label);
std::string NotebookTodayText();
std::string NotebookDailyRecap();
std::string NotebookLoad(const std::string& topic);
std::string NotebookListJson();
std::string NotebookForget(const std::string& topic);
std::string NotebookUndoForget(const std::string& topic);

std::vector<TopicInfo> NotebookTopics();
std::string NotebookActiveTopic();
std::string NotebookSessionSummary();

CharacterCard CharacterForTopic(const std::string& topic);
CharacterCard HomeCharacter();
std::vector<CharacterCard> CharacterList();
