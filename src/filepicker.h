// Adapted from Omacut (MIT, David Heinemeier Hansson).
#pragma once

#include <QList>
#include <QObject>
#include <QUrl>

class FilePicker : public QObject {
    Q_OBJECT

public:
    explicit FilePicker(QObject *parent = nullptr) : QObject(parent) {}
    virtual ~FilePicker() = default;

    virtual void pickFolders() = 0;

signals:
    void foldersSelected(const QList<QUrl> &urls);
    void failed(const QString &message);
};
