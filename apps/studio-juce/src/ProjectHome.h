#pragma once
#include "Desktop.h"
#include "HomeDesign.h"
#include <BinaryData.h>
#include <map>
#include <set>
#include <thread>
#include <mrs/version.hpp>
namespace ui {
#if defined(MRS_PROJECT_IMPORT_UI)
void decodeMp3(const std::filesystem::path&,const std::filesystem::path&,std::stop_token);
#endif
inline juce::File homeThumbnail(const juce::File& file){
    return file.getSiblingFile(file.getFileName()+".arrange.png");
}
struct HomeProject {
    juce::File file;
    juce::String relative;
    juce::File group;
    std::int64_t modified{},bytes{};
    bool folder{};
    int indent{};
    juce::Image image;
    std::vector<juce::File> mixes;
};
using HomeCovers=std::map<juce::String,juce::String>;
struct HomeProjects {std::vector<HomeProject> files,folders;juce::String error;};
inline HomeProjects findHomeProjects(const juce::File& root,const std::atomic<bool>* cancel=nullptr,const HomeCovers& covers={}){
    HomeProjects result;const std::filesystem::path base(root.getFullPathName().toWideCharPointer());std::error_code ec;
    if(!std::filesystem::exists(base,ec)){if(ec)result.error=juce::String(ec.message());return result;}
    std::filesystem::recursive_directory_iterator it(base,std::filesystem::directory_options::skip_permission_denied,ec),end;
    while(!ec&&it!=end){
        if(cancel&&cancel->load())return {};
        const auto entry=*it;std::error_code status;
        if(entry.path().filename().native().starts_with(L".mrs-dawproject-")||entry.is_symlink(status))it.disable_recursion_pending();
        else if(entry.is_directory(status)){
            juce::File dir(juce::String(entry.path().wstring().c_str()));
            HomeProject node;
            node.file=dir;
            node.relative=juce::String(entry.path().lexically_relative(base).wstring().c_str());
            node.folder=true;
            if(auto cover=covers.find(dir.getFullPathName());cover!=covers.end()){
                auto image=juce::ImageFileFormat::loadFrom(juce::File(cover->second));
                if(image.isValid()){
                    const auto scale=std::min({1.,900./image.getWidth(),400./image.getHeight()});
                    node.image=image.rescaled(std::max(1,int(image.getWidth()*scale)),std::max(1,int(image.getHeight()*scale)));
                }
            }
            result.folders.push_back(std::move(node));
        }
        else if(entry.is_regular_file(status)&&(juce::String(entry.path().extension().wstring().c_str()).equalsIgnoreCase(".mrsproject")||juce::String(entry.path().extension().wstring().c_str()).equalsIgnoreCase(".mrlive"))){
            juce::File f(juce::String(entry.path().wstring().c_str()));HomeProject item;
            item.file=f;
            item.relative=juce::String(entry.path().lexically_relative(base).wstring().c_str());
            item.modified=f.getLastModificationTime().toMilliseconds();
            item.bytes=f.getSize();
            if(f.hasFileExtension("mrsproject")){
                auto saved=juce::ImageFileFormat::loadFrom(homeThumbnail(f));
                if(saved.isValid()){
                    const double scale=std::min({1.,480./saved.getWidth(),270./saved.getHeight()});
                    item.image=saved.rescaled(juce::jmax(1,juce::roundToInt(saved.getWidth()*scale)),
                                              juce::jmax(1,juce::roundToInt(saved.getHeight()*scale)));
                }
                auto mixes=f.getParentDirectory().getChildFile("Mixdown").findChildFiles(juce::File::findFiles,false);
                for(const auto& mix:mixes)if(mix.hasFileExtension("wav;mp3"))item.mixes.push_back(mix);
                std::sort(item.mixes.begin(),item.mixes.end());
            }
            result.files.push_back(std::move(item));
        }
        it.increment(ec);
    }
    if(ec)result.error=juce::String(ec.message());
    // A project owns its leaf directory. Only its ancestors are browser groups.
    // Count before filtering so a search cannot change a project's parent.
    std::map<juce::String,int> descendants;
    for(const auto& item:result.files)if(item.file.hasFileExtension("mrsproject")){
        for(auto dir=item.file.getParentDirectory();dir!=root&&dir!=dir.getParentDirectory();dir=dir.getParentDirectory())
            ++descendants[dir.getFullPathName()];
    }
    // Projects is the standard storage root, not a user-created group.
    const auto storage=root.getChildFile("Projects");
    auto browserParent=[&](const juce::File& dir){return dir==storage?root:dir;};
    std::set<juce::String> groups;
    for(auto& item:result.files)if(item.file.hasFileExtension("mrsproject")){
        auto dir=item.file.getParentDirectory();
        if(dir!=root&&descendants[dir.getFullPathName()]==1)dir=dir.getParentDirectory();
        item.group=browserParent(dir);
        while(dir!=root&&groups.insert(dir.getFullPathName()).second)dir=dir.getParentDirectory();
    }
    groups.erase(storage.getFullPathName());
    for(auto& folder:result.folders)folder.group=browserParent(folder.file.getParentDirectory());
    std::erase_if(result.folders,[&](const auto& dir){return !groups.contains(dir.file.getFullPathName());});
    std::sort(result.files.begin(),result.files.end(),[](const auto& a,const auto& b){if(a.modified!=b.modified)return a.modified>b.modified;return a.relative.compareIgnoreCase(b.relative)<0;});return result;
}


// Home action button: painted here so the screen does not depend on the shared
// LookAndFeel geometry. Still a juce::TextButton, so existing lookups keep working.
class HomeAction final : public juce::TextButton {
public:
    enum Kind { primary, ghost, segment };
    HomeAction(const juce::String& text, Kind style, int icon = 0)
        : juce::TextButton(text), kind(style), glyph(icon) {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setWantsKeyboardFocus(true);
    }
    void paint(juce::Graphics& g) override {
        const auto b = getLocalBounds().toFloat();
        const bool on = getToggleState();
        const float radius = kind == segment ? 16.f : 6.f;
        auto fill = kind == primary ? HomeDesign::accent()
                  : kind == segment ? (on ? HomeDesign::raised() : juce::Colours::transparentBlack)
                                    : HomeDesign::surface();
        if ((kind == ghost || kind == segment) && isMouseOver(true)) fill = kind == segment ? HomeDesign::surface() : HomeDesign::hover();
        if (kind == primary && isMouseOver(true)) fill = HomeDesign::accent().brighter(0.08f);
        if (fill.getAlpha() > 0) { g.setColour(fill); g.fillRoundedRectangle(b, radius); }
        if (kind != segment) {
            g.setColour(kind == primary ? HomeDesign::accent().darker(0.25f) : HomeDesign::line());
            g.drawRoundedRectangle(b.reduced(0.5f), radius, 1.f);
        }
        auto ink = kind == primary ? HomeDesign::onAccent() : (on || kind == ghost ? HomeDesign::text() : HomeDesign::muted());
        if (!isEnabled()) ink = HomeDesign::muted().withAlpha(0.45f);
        g.setColour(ink);
        int textX = juce::roundToInt(b.getX()) + 16;
        if (glyph != 0) {
            const auto icon = juce::Rectangle<float>(b.getX() + 14.f, b.getCentreY() - 7.f, 14.f, 14.f);
            drawGlyph(g, icon, ink);
            textX = juce::roundToInt(icon.getRight()) + 8;
        }
        g.setFont(HomeDesign::uiSemibold(13.f));
        g.drawText(getButtonText(), textX, juce::roundToInt(b.getY()),
                   juce::roundToInt(b.getRight()) - textX - 14, juce::roundToInt(b.getHeight()),
                   juce::Justification::centredLeft, true);
        if (hasKeyboardFocus(true)) {
            g.setColour(HomeDesign::accent());
            g.drawRoundedRectangle(b.reduced(1.5f), kind == segment ? 15.f : 5.f, 2.f);
        }
    }
private:
    void drawGlyph(juce::Graphics& g, juce::Rectangle<float> area, juce::Colour ink) const {
        juce::Path path;
        if (glyph == 1) {                                       // plus
            path.startNewSubPath(area.getCentreX(), area.getY() + 2.f);
            path.lineTo(area.getCentreX(), area.getBottom() - 2.f);
            path.startNewSubPath(area.getX() + 2.f, area.getCentreY());
            path.lineTo(area.getRight() - 2.f, area.getCentreY());
        } else if (glyph == 2) {                                 // folder
            const auto r = area.reduced(1.f, 3.f);
            path.startNewSubPath(r.getX(), r.getBottom());
            path.lineTo(r.getX(), r.getY() + 2.f);
            path.lineTo(r.getX() + 5.f, r.getY() + 2.f);
            path.lineTo(r.getX() + 6.5f, r.getY() + 4.f);
            path.lineTo(r.getRight(), r.getY() + 4.f);
            path.lineTo(r.getRight(), r.getBottom());
            path.closeSubPath();
        } else if (glyph == 3) {                                 // refresh
            path.addCentredArc(area.getCentreX(), area.getCentreY(), area.getWidth() * 0.36f,
                               area.getHeight() * 0.36f, 0.f, 0.6f, juce::MathConstants<float>::twoPi - 0.4f, true);
        }
        g.setColour(ink);
        g.strokePath(path, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    Kind kind;
    int glyph;
};

// Magnifier drawn on top of the search field (does not take the mouse).
class SearchGlyph final : public juce::Component {
public:
    SearchGlyph() { setInterceptsMouseClicks(false, false); }
    void paint(juce::Graphics& g) override {
        const auto r = getLocalBounds().toFloat();
        g.setColour(HomeDesign::muted());
        g.drawEllipse(r.getCentreX() - 4.f, r.getCentreY() - 4.f, 7.f, 7.f, 1.3f);
        g.drawLine(r.getCentreX() + 2.f, r.getCentreY() + 2.f, r.getRight() - 1.f, r.getBottom() - 1.f, 1.3f);
    }
};

// Project Home — approved layout "Slate" + type scale D (2026-11-18).
// Every child that tests and the shell rely on keeps its component id:
// home-project-list, home-search, home-new, home-open, home-refresh, home-new-live,
// home-studio-tab, home-live-tab, home-resume.
class ProjectHome final : public juce::Component,private juce::ListBoxModel,private juce::Timer {
public:
    friend void projectHomeSmoke();
    juce::Rectangle<int> listPanel;
    explicit ProjectHome(Desktop& d):owner(d),root(juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("MR Studio")),list("MR Studio projects",this){

        homeTheme.applyPreview(HomeDesign::tokens());
        setLookAndFeel(&homeTheme);
        setComponentID("project-home");setName("MR Studio projects");
        list.setComponentID("home-project-list");list.setRowHeight(64);
        list.setColour(juce::ListBox::backgroundColourId,juce::Colours::transparentBlack);
        list.setMouseCursor(juce::MouseCursor::NormalCursor);
        list.addMouseListener(this, true); // rows are child components: track hover through them
        for(auto* c:std::array<juce::Component*,9>{&list,&create,&open,&reload,&filter,&resume,&createLive,&studioTab,&liveTab})addAndMakeVisible(c);
        resume.setComponentID("home-resume");resume.onClick=[this]{owner.showProjectHome(false);};
        create.setComponentID("home-new");open.setComponentID("home-open");reload.setComponentID("home-refresh");
        filter.setComponentID("home-search");filter.setTextToShowWhenEmpty(juce::String::fromUTF8("Поиск по имени и пути"),HomeDesign::muted());filter.setTitle("Search project names and paths");
        filter.setIndents(34, 0);addAndMakeVisible(searchIcon);
        createLive.setComponentID("home-new-live");createLive.onClick=[this]{owner.action(701);};
        studioTab.setComponentID("home-studio-tab");liveTab.setComponentID("home-live-tab");
        studioTab.onClick=[this]{live=false;applyFilter();};liveTab.onClick=[this]{live=true;applyFilter();};
        create.onClick=[this]{owner.action(1);};
        open.onClick=[this]{if(live)owner.choose(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[this](const auto& file){owner.launchLive(file,false);},"*.mrlive");else owner.action(2);};
        reload.onClick=[this]{rescan();};
#if defined(MRS_PROJECT_IMPORT_UI)
        addAndMakeVisible(importProject);importProject.setComponentID("home-import-project");
        importProject.onClick=[this]{
            juce::Component::SafePointer<Desktop> safe(&owner);
            owner.projectImportMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&importProject),[safe](int selected){
                if(safe&&(selected==Desktop::previewDawprojectAction||selected==Desktop::previewSongAction))safe->action(selected);
            });
        };
#endif
        filter.onTextChange=[this]{applyFilter();};
        setupLibrary();
        startTimerHz(10);
    }
    ~ProjectHome() override{closeSnapshot();stopMix();mixList.setModel(nullptr);list.removeMouseListener(this);setLookAndFeel(nullptr);stopTimer();cancel=true;if(worker.valid())worker.wait();list.setModel(nullptr);
        flushWrites();}
    void rescan(){if(worker.valid()){rescanPending=true;return;}cancel=false;const auto folder=root;worker=std::async(std::launch::async,[this,folder,art=covers]{return findHomeProjects(folder,&cancel,art);});scanning=true;reload.setEnabled(false);repaint();}
    bool loading() const{return scanning;}
    void visibilityChanged() override{if(isVisible())resized();else {closeSnapshot();stopMix();}}
    void scanRoot(const juce::File& folder){root=folder;rescan();}
    void pollScan(){if(!worker.valid()||worker.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;auto result=worker.get();projects=std::move(result.files);
        fileCount=projects.size();
        for(auto& dir:result.folders)projects.push_back(std::move(dir));error=result.error;scanning=false;reload.setEnabled(true);applyFilter();if(rescanPending){rescanPending=false;rescan();}}
    std::size_t projectCount() const{return matches.size();}
    const juce::File& projectFile(std::size_t i) const{return projects.at(matches.at(i)).file;}
    void openRow(int row){if(row<0||row>=static_cast<int>(visible.size()))return;const auto& node=projects[visible[row]];
        if(node.folder){
            if(grid())currentGroup=node.file;
            else if(!expanded.erase(node.relative))expanded.insert(node.relative);
            applyFilter();return;
        }
        const auto file=node.file;juce::Component::SafePointer<Desktop> safe(&owner);juce::MessageManager::callAsync([safe,file]{if(safe&&file.hasFileExtension("mrlive")){safe->run([&]{safe->launchLive(file,false);});return;}if(safe)safe->confirmDiscard([safe,file]{if(safe)safe->run([&]{safe->openFile(file);});});});}
    void resized() override{
        const int pad=20,top=44,rightW=narrow()?0:(live?328:372),gap=16;
        const int headY=top+26,actionsY=headY+82,contentY=actionsY+54,footerY=getHeight()-34;
        const int width=juce::jmax(320,getWidth()-2*pad);
        studioTab.setBounds(pad+width-172,headY+2,84,32);liveTab.setBounds(pad+width-88,headY+2,84,32);
        resume.setVisible(owner.canReturnToProject());resume.setBounds(pad+width-380,headY,190,32);
        create.setBounds(pad,actionsY,150,36);open.setBounds(pad+160,actionsY,116,36);reload.setBounds(pad+286,actionsY,126,36);
        createLive.setVisible(live);createLive.setBounds(pad+422,actionsY,130,36);
#if defined(MRS_PROJECT_IMPORT_UI)
        importProject.setVisible(!live&&!owner.standaloneLive);importProject.setBounds(pad+422,actionsY,140,36);
#endif
        const int searchW=narrow()?juce::jmax(160,width-546):300;filter.setBounds(pad+width-searchW,actionsY,searchW,36);
        searchIcon.setBounds(filter.getX()+11,filter.getY()+11,14,14);
        const int listW=rightW?width-rightW-gap:width;
        listPanel={pad,contentY,listW,juce::jmax(80,footerY-contentY-14)};
        view.setBounds(pad+12,contentY+6,134,30);
        sort.setBounds(pad+154,contentY+6,174,30);
        view.setVisible(!live);sort.setVisible(!live);
        const int mixY=contentY+266;
        mixList.setBounds(listPanel.getRight()+gap+12,mixY+32,rightW-24>0?rightW-24:0,juce::jmax(0,footerY-mixY-52-soundHeight()));
        mixList.setVisible(!live&&rightW>0);
        if(!grid()){columns=1;columnIndex=0;}
        list.setBounds(listPanel.getX(),listPanel.getY()+70,listPanel.getWidth(),juce::jmax(40,listPanel.getHeight()-70));
        back.setVisible(grid()&&currentGroup!=root&&filter.getText().isEmpty());
        back.setBounds(pad+12,contentY+40,102,26);
        layoutRows();
    }
    void paint(juce::Graphics& g) override{
        const int pad=20,top=44,rightW=narrow()?0:(live?328:372),gap=16;
        const int headY=top+26,actionsY=headY+82,contentY=actionsY+54,footerY=getHeight()-34;
        const int width=juce::jmax(320,getWidth()-2*pad);
        g.fillAll(HomeDesign::canvas());
        // top bar
        g.setColour(HomeDesign::line());g.fillRect(0,top-1,getWidth(),1);
        g.setColour(HomeDesign::accent());g.drawLine(20.f,22.f,27.f,17.f,1.6f);g.drawLine(27.f,17.f,34.f,22.f,1.6f);
        const auto brand=juce::String("MOON RIVER");const auto brandFont=HomeDesign::brandFont(12.5f);
        g.setFont(brandFont);g.setColour(HomeDesign::text());g.drawText(brand,46,14,140,18,juce::Justification::centredLeft,false);
        const int brandW=juce::GlyphArrangement::getStringWidthInt(brandFont,brand);
        g.setFont(HomeDesign::mono(10.5f).withExtraKerningFactor(.06f));g.setColour(HomeDesign::muted());g.drawText("STUDIO",54+brandW,14,80,18,juce::Justification::centredLeft,false);
        g.setFont(HomeDesign::mono(11.f));g.drawText(deviceLine(),getWidth()-pad-380,14,380,18,juce::Justification::centredRight,false);
        // header
        g.setFont(HomeDesign::display(34.f));g.setColour(HomeDesign::text());g.drawText(juce::String::fromUTF8("Проекты"),pad,headY-6,300,44,juce::Justification::centredLeft,false);
        g.setFont(HomeDesign::ui(13.f));g.setColour(HomeDesign::muted());g.drawText(summaryLine(),pad,headY+38,width-380,18,juce::Justification::centredLeft,false);
        paintStudioWordmark(g,headY,actionsY);
        // segmented control background
        const auto seg=juce::Rectangle<int>(pad+width-180,headY,180,36).toFloat();
        g.setColour(HomeDesign::surface());g.fillRoundedRectangle(seg,18.f);
        g.setColour(HomeDesign::line());g.drawRoundedRectangle(seg.reduced(.5f),18.f,1.f);
        const auto activeTab=(live?liveTab.getBounds():studioTab.getBounds()).toFloat().reduced(3.f);
        if(!activeTab.isEmpty()){g.setColour(HomeDesign::raised());g.fillRoundedRectangle(activeTab,16.f);g.setColour(HomeDesign::lineStrong());g.drawRoundedRectangle(activeTab.reduced(.5f),16.f,1.f);}
        // panels
        paintPanel(g,listPanel);
        const int rowsBottom=list.getY()+getGridRows()*list.getRowHeight();
        const int emptyTop=juce::jmax(listPanel.getY()+72,rowsBottom);
        if(listPanel.getBottom()-emptyTop>48){
            juce::Graphics::ScopedSaveState saved(g);
            g.reduceClipRegion(listPanel.getX()+1,emptyTop,listPanel.getWidth()-2,listPanel.getBottom()-emptyTop-1);
            const float x0=static_cast<float>(listPanel.getX()),x1=static_cast<float>(listPanel.getRight());
            const float low=static_cast<float>(listPanel.getBottom());
            const auto curve=[&](juce::Graphics& target,float y,float lift,juce::Colour c,float w){
                juce::Path p;p.startNewSubPath(x0,y);
                p.cubicTo(x0+(x1-x0)*.28f,y-lift,x0+(x1-x0)*.42f,y-lift*1.35f,x0+(x1-x0)*.55f,y-lift*.5f);
                p.cubicTo(x0+(x1-x0)*.68f,y+lift*.35f,x0+(x1-x0)*.82f,y-lift*.6f,x1,y-lift*.9f);
                target.setColour(c);target.strokePath(p,juce::PathStrokeType(w));
            };
            curve(g,low-26.f,26.f,HomeDesign::muted().withAlpha(.10f),1.f);
            curve(g,low-54.f,34.f,HomeDesign::accent().withAlpha(.12f),1.2f);
            curve(g,low-84.f,20.f,HomeDesign::muted().withAlpha(.07f),1.f);
        }
        if(rightW){const int cardH=juce::jmin(live?268:250,listPanel.getHeight()-16);paintPanel(g,{listPanel.getRight()+gap,contentY,rightW,cardH});
            const int soundY=contentY+cardH+16;if(live&&footerY-soundY>90)paintPanel(g,{listPanel.getRight()+gap,soundY,rightW,juce::jmin(150,footerY-soundY-14)});}
        // list headers
        g.setFont(HomeDesign::monoSmallCaps(10.5f));g.setColour(HomeDesign::muted());
        if(live)g.drawText(juce::String::fromUTF8("НЕДАВНИЕ"),listPanel.getX()+16,contentY+14,160,16,juce::Justification::centredLeft,false);
        g.drawText(juce::String(static_cast<int>(matches.size()))+" / "+juce::String(static_cast<int>(fileCount)),listPanel.getRight()-120,contentY+14,104,16,juce::Justification::centredRight,false);
        const auto cols=juce::Rectangle<int>(listPanel.getX(),contentY+40,listPanel.getWidth(),30);
        g.setColour(HomeDesign::line());g.fillRect(cols.getX(),cols.getBottom(),cols.getWidth(),1);
        g.setFont(HomeDesign::monoSmallCaps(10.f));g.setColour(HomeDesign::muted());
        if(grid()){
            const auto label=filter.getText().isNotEmpty()?juce::String::fromUTF8("РЕЗУЛЬТАТЫ ПОИСКА"):
                currentGroup==root?juce::String::fromUTF8("ПРОЕКТЫ"):currentGroup.getRelativePathFrom(currentGroup.isAChildOf(root.getChildFile("Projects"))?root.getChildFile("Projects"):root);
            g.drawText(label,cols.withTrimmedLeft(back.isVisible()?128:16),juce::Justification::centredLeft,true);
        }else{
        g.drawText(juce::String::fromUTF8("ПРОЕКТ"),cols.getX()+16,cols.getY()+8,200,14,juce::Justification::centredLeft,false);
        g.drawText(juce::String::fromUTF8("ИЗМЕНЁН"),cols.getRight()-(live?236:264),cols.getY()+8,130,14,juce::Justification::centredLeft,false);
        g.drawText(live?juce::String::fromUTF8("РАЗМЕР"):juce::String::fromUTF8("ЭСКИЗ"),cols.getRight()-(live?100:128),cols.getY()+8,84,14,juce::Justification::centredLeft,false);
        }
        // right column content
        if(rightW){paintDetails(g,{listPanel.getRight()+gap,contentY,rightW,juce::jmin(live?268:250,listPanel.getHeight()-16)});
            const int cardH=juce::jmin(live?268:250,listPanel.getHeight()-16);const int soundY=contentY+cardH+16;
            if(!live){
                auto box=juce::Rectangle<int>(listPanel.getRight()+gap,contentY+266,rightW,footerY-contentY-280-soundHeight());
                if(soundHeight()){
                    auto sound=box.withY(box.getBottom()+16).withHeight(soundHeight()-16);
                    paintPanel(g,sound);paintSound(g,sound);
                }
                if(box.getHeight()>30){
                    paintPanel(g,box);g.setColour(HomeDesign::muted());g.setFont(HomeDesign::uiSemibold(13.f));
                    g.drawText("Mixdown  /  "+juce::String(static_cast<int>(mixes.size())),box.reduced(16,0).removeFromTop(32),juce::Justification::centredLeft);
                }
            }else if(footerY-soundY>90)paintSound(g,{listPanel.getRight()+gap,soundY,rightW,juce::jmin(150,footerY-soundY-14)});}
        // footer
        g.setColour(HomeDesign::line());g.fillRect(0,footerY,getWidth(),1);
        g.setFont(HomeDesign::mono(10.5f));g.setColour(HomeDesign::muted());
        g.drawText(juce::String::fromUTF8("Библиотека: ")+root.getFullPathName(),pad,footerY+10,width-260,16,juce::Justification::centredLeft,false);
        g.drawText("MR Studio "+juce::String(std::string(mrs::desktop::application_version)),pad+width-240,footerY+10,240,16,juce::Justification::centredRight,false);
        // state text
        juce::String state;
        if(!error.isEmpty())state=error;else if(!owner.message.isEmpty())state=owner.message;
        if(state.isNotEmpty()){g.setFont(HomeDesign::ui(12.f));g.setColour(HomeDesign::warn());g.drawText(state,pad,footerY-22,width,18,juce::Justification::centredLeft,false);}
        if(visible.empty()){g.setFont(HomeDesign::ui(13.f));g.setColour(HomeDesign::muted());
            g.drawText(scanning?juce::String::fromUTF8("Поиск проектов…"):filter.getText().isEmpty()?(live?juce::String::fromUTF8("Показов не найдено. Создайте показ или откройте его из другого места."):juce::String::fromUTF8("Проектов не найдено. Начните с «Новый проект».")):juce::String::fromUTF8("Ничего не найдено"),
                list.getBounds().reduced(16),juce::Justification::centred);}
    }
    void capture(const juce::File& file,Arrangement& arrange){
        if(!file.hasFileExtension("mrsproject")||arrange.getLocalBounds().isEmpty())return;
        auto image=arrange.createComponentSnapshot(arrange.getLocalBounds(),true,1.f,juce::SoftwareImageType{});
        writes.addJob([image,target=homeThumbnail(file)]{
            juce::TemporaryFile temp(target);
            auto out=temp.getFile().createOutputStream();
            if(!out||!juce::PNGImageFormat().writeImageToStream(image,*out))return;
            out->flush();if(out->getStatus().failed())return;
            out.reset();temp.overwriteTargetFileWithTemporary();
        });
    }
private:
    // Native resizing includes the Windows frame. Apply the ratio to the image only.
    struct ImageBounds final:juce::ComponentBoundsConstrainer {
        EditorWindow* window{};
        void checkBounds(juce::Rectangle<int>& bounds,const juce::Rectangle<int>& previous,
                         const juce::Rectangle<int>& limits,bool top,bool left,bool bottom,bool right) override{
            juce::BorderSize<int> frame;
            if(window&&window->getPeer())
                if(auto border=window->getPeer()->getFrameSizeIfPresent())frame=*border;
            frame.subtractFrom(bounds);
            juce::ComponentBoundsConstrainer::checkBounds(bounds,frame.subtractedFrom(previous),limits,top,left,bottom,right);
            frame.addTo(bounds);
        }
    } imageBounds;
    std::unique_ptr<EditorWindow> snapshot;
    std::uint64_t snapshotRequest{};
    void closeSnapshot(){
        ++snapshotRequest;
        snapshot.reset();imageBounds.window=nullptr;
    }
    void displaySnapshot(const juce::String& title,const juce::Image& image){
        if(!image.isValid()){error=juce::String::fromUTF8("Не удалось открыть снимок аранжировки");return;}
        auto content=std::make_unique<juce::ImageComponent>();
        content->setImage(image,juce::RectanglePlacement::centred);
        const int w=juce::jmax(1,juce::roundToInt(image.getWidth()*.30));
        const int h=juce::jmax(1,juce::roundToInt(image.getHeight()*.30));
        content->setSize(w,h);
        snapshot=std::make_unique<EditorWindow>(title,content.release(),false);
        snapshot->setBackgroundColour(juce::Colour(studioDialogBackground));
        snapshot->setLookAndFeel(&homeTheme);
        snapshot->setResizable(true,false);
        imageBounds.window=snapshot.get();
        imageBounds.setMinimumSize(juce::jmin(w,160),juce::jmin(h,60));
        imageBounds.setFixedAspectRatio(double(image.getWidth())/image.getHeight());
        snapshot->setConstrainer(&imageBounds);
        snapshot->centreAroundComponent(this,w,h);
        snapshot->setOwner(owner);
        snapshot->setVisible(true);
        snapshot->toFront(true);
    }
    void openSnapshot(const juce::File& project){
        closeSnapshot();
        const auto request=snapshotRequest;
        juce::Component::SafePointer<ProjectHome> safe(this);
        writes.addJob([safe,request,project]{
            auto image=juce::ImageFileFormat::loadFrom(homeThumbnail(project));
            juce::MessageManager::callAsync([safe,request,project,image]{
                if(safe&&safe->snapshotRequest==request&&safe->isVisible())
                    safe->displaySnapshot(project.getFileNameWithoutExtension(),image);
            });
        });
    }
    static juce::Rectangle<int> previewFrame(int width,int height){
        return {width-128,(height-56)/2,120,56};
    }
    struct RowButton final:public juce::TextButton {
        explicit RowButton(const juce::String& text=juce::String()):juce::TextButton(text){setComponentID("home-project-name");setMouseCursor(juce::MouseCursor::PointingHandCursor);setWantsKeyboardFocus(false);}
        juce::String label;
        void paint(juce::Graphics& g) override {
            g.setFont(HomeDesign::uiSemibold(15.f));
            g.setColour(getState()!=juce::Button::buttonNormal||isMouseOver(true)?HomeDesign::accent():HomeDesign::text());
            g.drawText(label.isEmpty()?getButtonText():label,getLocalBounds(),juce::Justification::centredLeft,true);
            if(hasKeyboardFocus(true)){g.setColour(HomeDesign::accent());g.drawRect(getLocalBounds(),1);}
        }
    };
    class NameRow final:public juce::Component {
    public:
        RowButton name;int inset{16};
        NameRow(){setInterceptsMouseClicks(false,true);addAndMakeVisible(name);}
        void resized() override {const int w=juce::GlyphArrangement::getStringWidthInt(HomeDesign::uiSemibold(15.f),name.label.isEmpty()?name.getButtonText():name.label);name.setBounds(inset,getHeight()/2-22,juce::jmax(0,juce::jmin(getWidth()-inset-272,w+2)),22);}
    };
    void paintStudioWordmark(juce::Graphics& g,int headY,int actionsY)const{
        if(live||owner.standaloneLive)return;
        // Keep the mark centred in the window, not in the project list beside its sidebar.
        const int rightEdge=resume.isVisible()?resume.getX():studioTab.getX();
        const int halfWidth=juce::jmin(210,juce::jmin(getWidth()/2-340,rightEdge-getWidth()/2-16));
        if(halfWidth<64)return;
        static const auto wordmark=[]{
            const auto original=juce::ImageCache::getFromMemory(BinaryData::mrstudiowordmark_png,BinaryData::mrstudiowordmark_pngSize);
            // Remove the transparent canvas so the lettering, not the PNG margins, is centred.
            return original.isValid()?original.getClippedImage({192,325,1286,251}):juce::Image{};
        }();
        if(!wordmark.isValid())return;
        const juce::Graphics::ScopedSaveState saved(g);
        g.setOpacity(1.f);
        g.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
        const auto bounds=juce::Rectangle<int>{getWidth()/2-halfWidth,headY-16,2*halfWidth,actionsY-headY+4};
        g.drawImage(wordmark,bounds.toFloat(),juce::RectanglePlacement::centred);
    }
    void paintPanel(juce::Graphics& g,const juce::Rectangle<int>& area)const{
        g.setColour(HomeDesign::surface());g.fillRoundedRectangle(area.toFloat(),10.f);
        g.setColour(HomeDesign::line());g.drawRoundedRectangle(area.toFloat().reduced(.5f),10.f,1.f);
    }
    void paintDetails(juce::Graphics& g,const juce::Rectangle<int>& area)const{
        g.setFont(HomeDesign::monoSmallCaps(10.5f));g.setColour(HomeDesign::muted());
        g.drawText(juce::String::fromUTF8("ВЫБРАННЫЙ ПРОЕКТ"),area.getX()+16,area.getY()+14,200,16,juce::Justification::centredLeft,false);
        g.setColour(HomeDesign::line());g.fillRect(area.getX(),area.getY()+40,area.getWidth(),1);
        const auto row=itemAt(list.getSelectedRow());const HomeProject* item=row>=0&&row<static_cast<int>(visible.size())?&projects[visible[static_cast<std::size_t>(row)]]:nullptr;
        if(!item||item->folder){g.setFont(HomeDesign::ui(12.5f));g.setColour(HomeDesign::muted());
            g.drawText(juce::String::fromUTF8("Выберите проект в списке, чтобы увидеть детали."),area.reduced(16,0).withTrimmedTop(56),juce::Justification::topLeft,true);return;}
        int y=area.getY()+54;
        g.setFont(HomeDesign::display(19.f));g.setColour(HomeDesign::text());
        g.drawText(item->file.getFileNameWithoutExtension(),area.getX()+16,y,area.getWidth()-32,24,juce::Justification::centredLeft,true);y+=26;
        g.setFont(HomeDesign::mono(10.5f));g.setColour(HomeDesign::muted());
        g.drawFittedText(item->relative,area.getX()+16,y,area.getWidth()-32,32,juce::Justification::topLeft,2);y+=38;
        detailLine(g,area,y,juce::String::fromUTF8("Тип"),item->file.hasFileExtension("mrlive")?juce::String::fromUTF8("Показ Live"):juce::String::fromUTF8("Проект студии"));y+=26;
        detailLine(g,area,y,juce::String::fromUTF8("Изменён"),modifiedText(*item));y+=26;
        detailLine(g,area,y,juce::String::fromUTF8("Размер"),humanSize(item->bytes));y+=26;
        detailLine(g,area,y,juce::String::fromUTF8("Формат"),item->file.getFileExtension().toUpperCase());y+=30;
        if(y+30<area.getBottom()){
            g.setFont(HomeDesign::ui(11.5f));g.setColour(HomeDesign::muted());
            g.drawText(juce::String::fromUTF8("Двойной щелчок открывает проект"),area.getX()+16,y,area.getWidth()-32,18,juce::Justification::centredLeft,false);
        }
    }
    void detailLine(juce::Graphics& g,const juce::Rectangle<int>& area,int y,const juce::String& key,const juce::String& value)const{
        g.setFont(HomeDesign::ui(12.5f));g.setColour(HomeDesign::muted());g.drawText(key,area.getX()+16,y,120,18,juce::Justification::centredLeft,false);
        g.setFont(HomeDesign::mono(11.f));g.setColour(HomeDesign::text());g.drawText(value,area.getX()+140,y,area.getWidth()-156,18,juce::Justification::centredLeft,true);
    }
    void paintSound(juce::Graphics& g,const juce::Rectangle<int>& area)const{
        g.setFont(HomeDesign::monoSmallCaps(10.5f));g.setColour(HomeDesign::muted());
        g.drawText(juce::String::fromUTF8("ЗВУК"),area.getX()+16,area.getY()+14,120,16,juce::Justification::centredLeft,false);
        g.setColour(HomeDesign::line());g.fillRect(area.getX(),area.getY()+40,area.getWidth(),1);
        const auto status=owner.app.device_status();
        const bool running=status.phase==mrs::audio::DevicePhase::running;
        g.setColour(running?HomeDesign::ok():HomeDesign::warn());g.fillEllipse(area.getX()+17.f,area.getY()+59.f,7.f,7.f);
        g.setFont(HomeDesign::uiSemibold(13.f));g.setColour(HomeDesign::text());
        g.drawText(juce::String::fromUTF8(owner.app.audio_name().c_str()),area.getX()+32,area.getY()+52,area.getWidth()-48,18,juce::Justification::centredLeft,true);
        g.setFont(HomeDesign::mono(10.5f));g.setColour(HomeDesign::muted());
        g.drawText(soundLine(),area.getX()+32,area.getY()+72,area.getWidth()-48,16,juce::Justification::centredLeft,true);
    }
    juce::String modifiedText(const HomeProject& item)const{return juce::Time(item.modified).formatted("%d.%m.%Y, %H:%M");}
    static juce::String humanSize(juce::int64 bytes){
        static const char* units[]={"\xd0\x91","\xd0\x9a\xd0\x91","\xd0\x9c\xd0\x91","\xd0\x93\xd0\x91","\xd0\xa2\xd0\x91"};
        double value=static_cast<double>(bytes);int unit=0;
        while(value>=1024.0&&unit<4){value/=1024.0;++unit;}
        const auto number=unit==0?juce::String(bytes):juce::String(value,1).replaceCharacter('.',',');
        return number+" "+juce::String::fromUTF8(units[unit]);
    }
    juce::String deviceLine()const{return juce::String::fromUTF8(owner.app.audio_name().c_str())+"  \xc2\xb7  "+juce::String(static_cast<int>(owner.project()->sample_rate/1000.))+juce::String::fromUTF8(" кГц");}
    juce::String soundLine()const{
        const auto status=owner.app.device_status();
        const auto ms=[](double value){return std::isfinite(value)&&value>=0?juce::String(value,1):juce::String("--");};
        return juce::String(static_cast<int>(owner.project()->sample_rate/1000.))+juce::String::fromUTF8(" кГц  ·  I ")+ms(status.input_latency_ms)+juce::String::fromUTF8(" / O ")+ms(status.output_latency_ms)+" ms";
    }
    juce::String summaryLine()const{
        const auto count=static_cast<int>(fileCount);
        juce::String text=juce::String(count)+juce::String::fromUTF8(" проектов");
        if(fileCount)text+=juce::String::fromUTF8("  ·  последний изменён ")+modifiedText(projects.front());
        return text;
    }
    int soundHeight()const{return getHeight()>=840?120:0;}
    bool narrow()const{return getWidth()<1040;}
    juce::Component* refreshComponentForRow(int row,bool,juce::Component* existing) override {
        if(grid()||row<0||row>=getNumRows()){delete existing;return nullptr;}
        if(projects[visible[row]].folder){delete existing;return nullptr;}
        auto* item=dynamic_cast<NameRow*>(existing);if(!item){delete existing;item=new NameRow;}
        const auto& project=projects[visible[static_cast<std::size_t>(row)]];
        item->inset=16+project.indent;item->name.label=project.file.getFileNameWithoutExtension();
        item->name.setButtonText(item->name.label);
        item->name.setTitle("Open "+project.file.getFileName());item->name.setTooltip(project.relative);
        juce::Component::SafePointer<ProjectHome> safe(this);item->name.onClick=[safe,row]{if(safe)safe->openRow(row);};item->resized();return item;
    }
    int getGridRows()const{return (static_cast<int>(visible.size())+columns-1)/columns;}
    int getNumRows() override{return getGridRows();}
    juce::String getNameForRow(int row) override{return row>=0&&row<getNumRows()?projects[visible[row*columns]].relative:juce::String();}
    void paintListBoxItem(int row,juce::Graphics& g,int width,int height,bool selected) override{
        if(grid()){if(row>=0)paintTiles(g,row,selected);return;}
        if(row<0||row>=getNumRows())return;const auto& item=projects[visible[static_cast<std::size_t>(row)]];
        const auto bounds=juce::Rectangle<int>(0,0,width,height);
        const bool hovered=hoverRow==row;
        if(selected)g.setColour(HomeDesign::raised());else if(hovered)g.setColour(HomeDesign::hover());else g.setColour(HomeDesign::surface());
        g.fillRect(bounds);
        g.setColour(HomeDesign::line().withAlpha(.55f));g.fillRect(0,height-1,width,1);
        if(selected){g.setColour(HomeDesign::accent());g.fillRoundedRectangle(0.f,8.f,2.f,static_cast<float>(height-16),1.f);}
        g.setColour(HomeDesign::muted());g.setFont(HomeDesign::projectPathFont());
        if(item.folder){paintFolder(g,item,bounds);return;}
        g.drawText(item.relative,16+item.indent,height/2+2,width-(live?260:288)-item.indent,16,juce::Justification::centredLeft,true);
        g.setFont(HomeDesign::mono(12.f));g.drawText(modifiedText(item),width-(live?236:264),height/2-8,130,16,juce::Justification::centredLeft,false);
        if(!live){
            const auto frame=previewFrame(width,height);
            g.setColour(HomeDesign::line());g.fillRoundedRectangle(frame.toFloat(),4.f);
            if(item.image.isValid())g.drawImage(item.image,frame.toFloat(),juce::RectanglePlacement::centred);
            else {g.setColour(HomeDesign::muted());for(int i=0;i<3;++i)g.fillRect(frame.getCentreX()-27,frame.getCentreY()-11+i*9,54-i*10,3);}
        }else g.drawText(humanSize(item.bytes),width-100,24,84,16,juce::Justification::centredLeft,false);
        if(item.file.hasFileExtension("mrlive")){
            const auto pill=juce::Rectangle<float>(static_cast<float>(width-270),static_cast<float>(height-39),40.f,17.f);
            g.setColour(HomeDesign::warn().withAlpha(.14f));g.fillRoundedRectangle(pill,4.f);
            g.setColour(HomeDesign::warn().withAlpha(.55f));g.drawRoundedRectangle(pill.reduced(.5f),4.f,1.f);
            g.setColour(HomeDesign::warn());g.setFont(HomeDesign::monoSmallCaps(9.f));
            g.drawText(juce::String::fromUTF8("ШОУ"),pill,juce::Justification::centred,false);
        }
    }
    void mouseMove(const juce::MouseEvent& e) override{
        const auto point=list.getLocalPoint(e.eventComponent,e.getPosition());
        const int row=list.getRowContainingPosition(point.x,point.y);
        if(row!=hoverRow){hoverRow=row;list.repaint();}
    }
    void mouseExit(const juce::MouseEvent&) override{if(hoverRow!=-1){hoverRow=-1;list.repaint();}}
    void listBoxItemClicked(int row,const juce::MouseEvent& e) override{if(row<0||row>=getNumRows())return;
        if(grid()){
            for(int col=0;col<columns;++col){
                const int index=row*columns+col;
                if(!tile(col).contains(e.getPosition())||index>=static_cast<int>(visible.size()))continue;
                const auto& node=projects[visible[index]];
                columnIndex=col;selectedRowsChanged(row);list.repaint();
                if(node.folder){
                    if(e.mods.isPopupMenu()||(e.x>=tile(col).getRight()-82&&e.y>=tile(col).getBottom()-34))chooseCover(node.file);
                    else if(e.getNumberOfClicks()==1)openRow(index);
                }else if(e.mods.isLeftButtonDown()){
                    if(node.image.isValid()&&e.y<tile(col).getBottom()-34){
                        if(e.getNumberOfClicks()==1)openSnapshot(node.file);
                    }else if(e.getNumberOfClicks()>1)openRow(index);
                }
                return;
            }
            return;
        }
        const auto& node=projects[visible[row]];
        if(node.folder){
            if(e.mods.isPopupMenu()||e.x>=list.getWidth()-120)chooseCover(node.file);
            else if(e.getNumberOfClicks()==1)openRow(row);
            return;
        }
        list.selectRow(row);
        if(!live&&node.image.isValid()&&e.mods.isLeftButtonDown()&&
           previewFrame(e.eventComponent->getWidth(),list.getRowHeight()).contains(e.getPosition())){
            if(e.getNumberOfClicks()==1)openSnapshot(node.file);
            return;
        }
        if(e.mods.isLeftButtonDown()&&e.getNumberOfClicks()>1)openRow(row);repaint();}
    void returnKeyPressed(int row) override{openRow(itemAt(row));}
    struct MixModel final:juce::ListBoxModel {
        ProjectHome& page;
        explicit MixModel(ProjectHome& p):page(p){}
        int getNumRows() override{return static_cast<int>(page.mixes.size());}
        void paintListBoxItem(int row,juce::Graphics& g,int width,int height,bool selected) override{
            if(row<0||row>=getNumRows())return;
            if(selected)g.fillAll(HomeDesign::raised());
            const bool active=row==page.playing;
            g.setColour(active?HomeDesign::accent():HomeDesign::text());
            if(active)g.fillRect(6,10,10,10);
            else {juce::Path icon;icon.addTriangle(6,9,6,21,16,15);g.fillPath(icon);}
            g.setFont(HomeDesign::ui(13.f));
            g.drawText(page.mixes[row].getFileName(),26,0,width-30,height,juce::Justification::centredLeft,true);
        }
        void listBoxItemClicked(int row,const juce::MouseEvent&) override{page.toggleMix(row);}
        void returnKeyPressed(int row) override{page.toggleMix(row);}
    };
    std::vector<juce::File> mixes;
    MixModel mixModel{*this};
    juce::ListBox mixList{"Mixdown",&mixModel};
    int playing{-1};
    std::stop_source decodeStop;
    using Temp=std::shared_ptr<juce::TemporaryFile>;
    Temp decoded;
    std::future<Temp> decoding;
    juce::File pendingMix;
    void stopMix(){
        decodeStop.request_stop();
        if(playing>=0)owner.app.stop_library_preview();
        playing=-1;pendingMix=juce::File();decoded.reset();mixList.repaint();
    }
    void selectedRowsChanged(int row) override{
        stopMix();mixes.clear();
        const int index=itemAt(row);
        if(index>=0&&index<static_cast<int>(visible.size()))mixes=projects[visible[index]].mixes;
        mixList.deselectAllRows();mixList.updateContent();repaint();
    }
    void startMix(const juce::File& file){
        if(!owner.app.play_library_preview(std::filesystem::path(file.getFullPathName().toWideCharPointer()))){
            stopMix();error=juce::String::fromUTF8("Проверьте настройки аудиоустройства");
        }
    }
    void toggleMix(int row){
        const bool same=row==playing;
        stopMix();error.clear();
        if(same||row<0||row>=static_cast<int>(mixes.size()))return;
        owner.run([&]{
            if(owner.app.audio_name()=="Offline clock (no sound)"||owner.app.audio_name()=="Disconnected")
                owner.reconnectDevice(true);
            if(!owner.testing&&owner.app.audio_name()=="Offline clock (no sound)"){owner.audioSettings();return;}
            playing=row;
            const auto file=mixes[row];
            if(file.hasFileExtension("mp3"))pendingMix=file;
            else startMix(file);
        });
    }
    void pollMix(){
#if defined(MRS_PROJECT_IMPORT_UI)
        if(decoding.valid()){
            if(decoding.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
            auto temp=decoding.get();
            if(!decodeStop.stop_requested()){
                decoded=std::move(temp);
                if(decoded)startMix(decoded->getFile());
                else {stopMix();error=juce::String::fromUTF8("Не удалось прочитать MP3");}
            }
        }
        if(pendingMix!=juce::File()){
            decodeStop=std::stop_source{};
            decoding=std::async(std::launch::async,[file=pendingMix,token=decodeStop.get_token()]()->Temp{
                try{
                    auto temp=std::make_shared<juce::TemporaryFile>(".wav");
                    decodeMp3(std::filesystem::path(file.getFullPathName().toWideCharPointer()),
                              std::filesystem::path(temp->getFile().getFullPathName().toWideCharPointer()),token);
                    return temp;
                }catch(...){return {};}
            });
            pendingMix=juce::File();return;
        }
#endif
        if(playing>=0){
            const auto state=owner.app.library_preview_state();
            if(state.failed)error=juce::String::fromUTF8("Не удалось прочитать аудиофайл");
            if(state.failed||!state.playing)stopMix();
        }
    }

    HomeAction view{"",HomeAction::ghost},sort{"",HomeAction::ghost};
    HomeCovers covers;
    std::set<juce::String> expanded;
    juce::File currentGroup;
    HomeAction back{juce::String::fromUTF8("← Назад"),HomeAction::ghost};
    int columns{1},tileWidth{192},columnIndex{};
    bool grid()const{return cards&&!live;}
    int itemAt(int row)const{return row<0?-1:row*columns+columnIndex;}
    juce::Rectangle<int> tile(int column)const{
        return {12+column*(tileWidth+12),6,tileWidth,tileWidth/16*9};
    }
    void layoutRows(){
        const int available=juce::jmax(32,list.getWidth()-44);
        const int count=grid()?juce::jmax(1,available/230):1;
        if(columns!=count){columnIndex=0;list.deselectAllRows();selectedRowsChanged(-1);}
        columns=count;
        tileWidth=juce::jmax(16,((available+12)/columns-12)/16*16);
        list.setRowHeight(grid()?tile(0).getHeight()+12:64);
        list.updateContent();
    }
    void paintTiles(juce::Graphics& g,int row,bool selected){
        for(int col=0;col<columns;++col){
            const int index=row*columns+col;
            if(index>=static_cast<int>(visible.size()))break;
            const auto& node=projects[visible[index]];
            auto box=tile(col);
            const auto frame=box.toFloat();
            juce::Path shape;shape.addRoundedRectangle(frame,7.f);
            juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(shape);
            g.setColour(HomeDesign::raised());g.fillRect(box);
            if(node.image.isValid()){
                g.drawImage(node.image,frame,node.folder?juce::RectanglePlacement::fillDestination:juce::RectanglePlacement::centred);
            }else{
                const float x=frame.getCentreX()-24,y=frame.getCentreY()-26;
                g.setColour(node.folder?HomeDesign::accent():HomeDesign::muted().withAlpha(.55f));
                if(node.folder){
                    g.fillRoundedRectangle(x,y,48,31,4);g.fillRoundedRectangle(x,y-6,21,12,3);
                }else for(int i=0;i<3;++i)g.fillRoundedRectangle(x,y+float(i*10),48.f-float(i*7),5,2);
            }
            auto caption=box.removeFromBottom(34);
            g.setColour(juce::Colours::black.withAlpha(.74f));g.fillRect(caption);
            if(node.folder){
                g.setColour(HomeDesign::accent());g.setFont(HomeDesign::ui(12.f));
                g.drawText(juce::String::fromUTF8("Обложка…"),caption.removeFromRight(82),juce::Justification::centred);
                g.fillRoundedRectangle(float(caption.getX()+10),float(caption.getY()+13),15,10,2);
                g.fillRoundedRectangle(float(caption.getX()+10),float(caption.getY()+10),7,5,1);
                caption.removeFromLeft(22);
            }
            g.setColour(HomeDesign::text());g.setFont(HomeDesign::uiSemibold(14.f));
            g.drawText(node.folder?node.file.getFileName():node.file.getFileNameWithoutExtension(),caption.reduced(10,0),juce::Justification::centredLeft,true);
            if(selected&&columnIndex==col){g.setColour(HomeDesign::accent());g.drawRoundedRectangle(frame.reduced(1.f),6.f,2.f);}
        }
    }
    std::size_t fileCount{};
    std::vector<std::size_t> matches;
    int order{};
    bool cards{};
    juce::File settings;
    std::unique_ptr<juce::FileChooser> coverPicker;
    juce::ThreadPool writes{1};
    void setupLibrary(){
        if(!owner.testing&&!owner.standaloneLive){
            settings=juce::File(juce::String(owner.prefsFile.wstring().c_str())).getSiblingFile("home-library.xml");
            restoreSettings();
        }
        setupControls();
    }
    void restoreSettings(){
        if(auto xml=juce::XmlDocument::parse(settings)){
                cards=xml->getBoolAttribute("cards");
                order=juce::jlimit(0,3,xml->getIntAttribute("order"));
                for(auto* entry:xml->getChildIterator()){
                    if(entry->hasTagName("cover"))covers[entry->getStringAttribute("folder")]=entry->getStringAttribute("image");
                }
        }
    }
    void setupControls(){
        back.setComponentID("home-up");addChildComponent(back);
        back.onClick=[this]{
            for(const auto& folder:projects)if(folder.folder&&folder.file==currentGroup){currentGroup=folder.group;break;}
            applyFilter();
        };
        view.setComponentID("home-view");sort.setComponentID("home-sort");
        mixList.setComponentID("home-mixdown");mixList.setRowHeight(30);
        mixList.setColour(juce::ListBox::backgroundColourId,juce::Colours::transparentBlack);
        addAndMakeVisible(view);addAndMakeVisible(sort);addAndMakeVisible(mixList);
        view.onClick=[this]{cards=!cards;applyFilter();persist();};
        sort.onClick=[this]{order=(order+1)%4;applyFilter();persist();};
        applyFilter();
    }
    void flushWrites(){
        while(auto* job=writes.getJob(0))writes.waitForJobToFinish(job,-1);
    }
    void persist(){
        if(settings==juce::File())return;
        juce::XmlElement xml("home");
        xml.setAttribute("cards",cards);xml.setAttribute("order",order);
        for(const auto& [folder,image]:covers){
            auto* entry=xml.createNewChildElement("cover");
            entry->setAttribute("folder",folder);entry->setAttribute("image",image);
        }
        writes.addJob([file=settings,data=xml.toString()]{file.replaceWithText(data);});
    }
    void chooseCover(juce::File folder){
        coverPicker=std::make_unique<juce::FileChooser>(juce::String::fromUTF8("Обложка папки"),juce::File{},"*.jpg;*.jpeg;*.png");
        juce::Component::SafePointer<ProjectHome> safe(this);
        coverPicker->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
            [safe,folder](const juce::FileChooser& picker){
                auto image=picker.getResult();
                if(!safe||image==juce::File())return;
                safe->covers[folder.getFullPathName()]=image.getFullPathName();
                safe->cards=true;safe->persist();safe->rescan();
            });
    }
    void paintFolder(juce::Graphics& g,const HomeProject& node,juce::Rectangle<int> bounds){
        auto box=bounds.reduced(10,4).withTrimmedLeft(node.indent);
        const auto x=float(box.getX()+10),y=float(box.getCentreY());
        g.setColour(HomeDesign::accent());
        juce::Path arrow;
        if(!expanded.contains(node.relative))arrow.addTriangle(x,y-5,x,y+5,x+6,y);
        else arrow.addTriangle(x,y-3,x+10,y-3,x+5,y+3);
        g.fillPath(arrow);g.fillRoundedRectangle(float(x+18),float(y-5),19,13,2);
        g.fillRoundedRectangle(float(x+18),float(y-8),9,7,2);
        g.setFont(HomeDesign::ui(12.f));
        g.drawText(juce::String::fromUTF8("Обложка…"),box.removeFromRight(100),juce::Justification::centred);
        g.setColour(HomeDesign::text());g.setFont(HomeDesign::uiSemibold(15.f));
        g.drawText(node.file.getFileName(),box.withTrimmedLeft(58),juce::Justification::centredLeft,true);
    }
    void applyFilter(){
        closeSnapshot();
        studioTab.setToggleState(!live,juce::dontSendNotification);liveTab.setToggleState(live,juce::dontSendNotification);
        view.setButtonText(juce::String::fromUTF8(cards?"Карточки":"Дерево"));
        const char* labels[]={"Сначала новые","Сначала старые","Название А → Я","Название Я → А"};
        sort.setButtonText(juce::String::fromUTF8(labels[order]));
        list.deselectAllRows();selectedRowsChanged(-1);visible.clear();matches.clear();
        std::map<juce::String,std::vector<std::size_t>> children;
        columnIndex=0;
        const auto query=filter.getText();
        for(std::size_t i=0;i<fileCount;++i){
            const auto& item=projects[i];
            if(!item.file.hasFileExtension(live?"mrlive":"mrsproject")||!item.relative.containsIgnoreCase(query))continue;
            matches.push_back(i);
            if(!live)children[(query.isEmpty()?item.group:root).getFullPathName()].push_back(i);
        }
        if(live)visible=matches;
        else {
            bool valid=false;
            for(auto i=fileCount;i<projects.size();++i){
                const auto& dir=projects[i];
                if(dir.file==currentGroup)valid=true;
                if(query.isEmpty())children[dir.group.getFullPathName()].push_back(i);
            }
            if(!valid)currentGroup=root;
            auto visit=[&](auto&& self,const juce::File& dir,int indent)->void{
                auto& rows=children[dir.getFullPathName()];
                std::sort(rows.begin(),rows.end(),[this](auto a,auto b){
                    const auto& left=projects[a];const auto& right=projects[b];
                    if(left.folder!=right.folder)return left.folder;
                    if(!left.folder&&order<2&&left.modified!=right.modified)
                        return order==0?left.modified>right.modified:left.modified<right.modified;
                    const int cmp=left.file.getFileName().compareNatural(right.file.getFileName());
                    if(!cmp)return left.relative.compareNatural(right.relative)<0;
                    return !left.folder&&order==3?cmp>0:cmp<0;
                });
                for(auto index:rows){
                    auto& node=projects[index];node.indent=indent;visible.push_back(index);
                    if(node.folder&&!grid()&&expanded.contains(node.relative))
                        self(self,node.file,std::min(144,indent+16));
                }
            };
            visit(visit,grid()&&query.isEmpty()?currentGroup:root,0);
        }
        resized();list.getViewport()->setViewPosition(0,0);repaint();
    }

    void timerCallback() override{try{pollScan();pollMix();if(owner.canReturnToProject()!=resume.isVisible())resized();repaint();}catch(const std::exception& e){scanning=false;reload.setEnabled(true);error=juce::String::fromUTF8(e.what());repaint();}}
    Theme homeTheme;
    Desktop& owner;juce::File root;juce::ListBox list;int hoverRow{-1};bool live{};
    HomeAction createLive{juce::String::fromUTF8("Новый показ"),HomeAction::ghost};
    HomeAction studioTab{juce::String::fromUTF8("Студия"),HomeAction::segment};
    HomeAction liveTab{juce::String("Live"),HomeAction::segment};
    HomeAction create{juce::String::fromUTF8("Новый проект"),HomeAction::primary,1};
    HomeAction open{juce::String::fromUTF8("Открыть…"),HomeAction::ghost,2};
    HomeAction reload{juce::String::fromUTF8("Обновить"),HomeAction::ghost,3};
    HomeAction resume{juce::String::fromUTF8("Продолжить сессию"),HomeAction::ghost};
#if defined(MRS_PROJECT_IMPORT_UI)
    HomeAction importProject{juce::String::fromUTF8("Импорт проекта…"),HomeAction::ghost};
#endif
    SearchGlyph searchIcon;juce::TextEditor filter;
    std::vector<HomeProject> projects;std::vector<std::size_t> visible;std::future<HomeProjects> worker;std::atomic<bool> cancel{};bool scanning{},rescanPending{};juce::String error;
};
}
