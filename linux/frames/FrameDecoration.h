#ifndef HDESKTOP_FRAME_DECORATION_H
#define HDESKTOP_FRAME_DECORATION_H

#include "FrameRenderer.h"
#include "XfwmTheme.h"

#include <KDecoration3/Decoration>
#include <KDecoration3/DecorationButton>
#include <KDecoration3/DecorationThemeProvider>

#include <QVariantList>

namespace HFrames {

// A button only has a place and a click: the picture is drawn with the rest of the frame, from the theme.
class DecorationButton : public KDecoration3::DecorationButton {
	Q_OBJECT
public:
	DecorationButton(KDecoration3::DecorationButtonType type, KDecoration3::Decoration* decoration, QObject* parent = nullptr);
	void paint(QPainter*, const QRectF&) override {}
};

// The themes this plugin offers: every folder with a themerc in the data folders (hdesktop/frames/<name>)
class ThemeProvider : public KDecoration3::DecorationThemeProvider {
	Q_OBJECT
public:
	explicit ThemeProvider(QObject* parent = nullptr, const QVariantList& args = QVariantList());
	QList<KDecoration3::DecorationThemeMetaData> themes() const override;
};

class Decoration : public KDecoration3::Decoration {
	Q_OBJECT
public:
	explicit Decoration(QObject* parent = nullptr, const QVariantList& args = QVariantList());
	void paint(QPainter* painter, const QRectF& repaintArea) override;

	// the folders that hold themes, and the folder of one of them
	static QStringList themeNames();
	static QString themeDirectory(const QString& name);

protected:
	bool init() override;

private slots:
	void updateLayout();

private:
	FrameParams params() const;

	QString fThemeName;
	XfwmTheme fTheme;
	FrameLayout fLayout;
	DecorationButton* fButtons[ButtonCount] = {};
};

}	// namespace HFrames

#endif
